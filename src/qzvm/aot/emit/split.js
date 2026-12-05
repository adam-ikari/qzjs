/* split.js — algorithmic wasm/interp partition at loop-body granularity.
 *
 * The cost model treats operations that cross the wasm/JS boundary (property
 * access, element access, object/array literals, string literals, builtin
 * member calls) as interp-favouring, and pure arithmetic/control flow as
 * wasm-favouring.  A loop body is replaced by one call to a JS fragment when
 * its boundary ratio, hotness and safety constraints pass.  Nothing here
 * keys on JSON or on a function name; the same rule applies to every AST.
 */
"use strict";
const ts = require("typescript");
const { stripTsTypes, BUILTIN_GLOBALS } = require("./consts.js");
const { funcMode } = require("./layout.js");

function isLoop(n) {
    return ts.isForStatement(n) || ts.isWhileStatement(n) || ts.isDoStatement(n)
        || ts.isForOfStatement(n) || ts.isForInStatement(n);
}
function addBinding(name, out) {
    if (ts.isIdentifier(name)) out.add(name.text);
    else if (ts.isObjectBindingPattern(name) || ts.isArrayBindingPattern(name)) {
        for (const el of name.elements) if (ts.isBindingElement(el)) addBinding(el.name, out);
    }
}

/* Names visible to the fragment: function parameters and declarations that
 * start before the candidate block.  Declarations after the block are not
 * passed as values (TDZ/order would change). */
function collectOuter(f, block, sf, out) {
    for (const p of f.parameters) addBinding(p.name, out);
    const limit = block.getStart(sf);
    for (const st of f.body.statements) {
        if (st.getStart(sf) >= limit) continue;
        if (ts.isVariableStatement(st)) {
            for (const d of st.declarationList.declarations) {
                const init = d.initializer;
                if (init && (ts.isArrowFunction(init) || ts.isFunctionExpression(init) || ts.isClassExpression(init))) continue;
                addBinding(d.name, out);
            }
        }
    }
    /* Loop heads enclosing this body are in scope inside the body even though
     * their declarations are not direct function-body statements. */
    let cur = block;
    while (cur && cur !== f.body) {
        const p = cur.parent;
        if (p && isLoop(p)) {
            const init = p.initializer;
            if (init && ts.isVariableDeclarationList(init)) {
                for (const d of init.declarations) addBinding(d.name, out);
            }
        }
        cur = p;
    }
}

function collectInner(block, out) {
    for (const st of block.statements) {
        if (ts.isVariableStatement(st)) {
            for (const d of st.declarationList.declarations) addBinding(d.name, out);
        }
    }
}

function isTypeNode(n) {
    return typeof ts.isTypeNode === "function" && ts.isTypeNode(n);
}

/* Return {boundary, native, topCall, free, output, alloc, nonNumericFree, score}
 * or null. allowAlloc scores allocating loops for whole-function interp instead
 * of rejecting them (the per-iteration bridge cannot safely run those). */
function analyzeBlock(block, sf, outerNames, knownTop, checker, opts = {}) {
    const allowAlloc = !!opts.allowAlloc;
    const allowLoopControl = !!opts.allowLoopControl;
    const allowNestedDecls = !!opts.allowNestedDecls;
    const allowLowBoundary = !!opts.allowLowBoundary;
    const numericFreeOnly = opts.numericFreeOnly !== false;
    const inner = new Set();
    collectInner(block, inner);
    const free = [];
    const freeSet = new Set();
    const freeNodes = new Map();
    const assigned = new Set();
    let boundary = 0, native = 0, topCall = false, unsupported = false, alloc = false;
    const markUnsupported = () => { unsupported = true; };

    const addFree = (name, node) => {
        if (freeSet.has(name)) return;
        freeSet.add(name);
        free.push(name);
        if (node) freeNodes.set(name, node);
    };
    const walk = (n) => {
        if (!n || unsupported) return;
        if (isTypeNode(n)) return;
        if (ts.isThisKeyword ? ts.isThisKeyword(n) : n.kind === ts.SyntaxKind.ThisKeyword) { markUnsupported(n); return; }
        if (n.kind === ts.SyntaxKind.SuperKeyword) { markUnsupported(n); return; }
        if (ts.isBreakStatement(n) || ts.isContinueStatement(n)) {
            /* The fragment bridge can only replace a loop body that has no
             * local control transfer. Whole-function interp keeps the loop
             * intact, so nested break/continue is not a reason to reject it. */
            if (!allowLoopControl) markUnsupported(n);
            return;
        }
        if (ts.isAwaitExpression(n) || ts.isYieldExpression(n) || ts.isReturnStatement(n)
            || ts.isThrowStatement(n) || ts.isTryStatement(n) || ts.isDebuggerStatement(n)
            || ts.isLabeledStatement(n) || ts.isSwitchStatement(n) || ts.isDeleteExpression(n)) { markUnsupported(n); return; }
        if (ts.isFunctionDeclaration(n) || ts.isFunctionExpression(n) || ts.isArrowFunction(n)
            || ts.isClassDeclaration(n) || ts.isClassExpression(n) || ts.isMethodDeclaration(n)
            || ts.isGetAccessorDeclaration(n) || ts.isSetAccessorDeclaration(n)) {
            markUnsupported(n); return;
        }
        if (ts.isNewExpression(n)) {
            if (!allowAlloc) { markUnsupported(n); return; }
            alloc = true; boundary += 2;
        }
        if (ts.isVariableStatement(n) && !(n.declarationList.flags & (ts.NodeFlags.Let | ts.NodeFlags.Const))) {
            markUnsupported(n); return;   // var would escape the fragment scope
        }
        if (ts.isVariableDeclarationList(n) && !(n.flags & (ts.NodeFlags.Let | ts.NodeFlags.Const))) {
            markUnsupported(n); return;   // for (var ...) escapes
        }
        if (ts.isVariableDeclaration(n)) {
            const names = new Set();
            addBinding(n.name, names);
            for (const nm of names) if (!inner.has(nm)) { if (allowNestedDecls) inner.add(nm); else { markUnsupported(n); return; } }
            if (n.initializer) walk(n.initializer);
            return;
        }
        if (ts.isIdentifier(n)) {
            const p = n.parent;
            const skip = p && ((ts.isPropertyAccessExpression(p) && p.name === n)
                || (ts.isQualifiedName(p) && p.right === n)
                || (ts.isVariableDeclaration(p) && p.name === n)
                || (ts.isPropertyAssignment(p) && p.name === n)
                || (ts.isParameter(p) && p.name === n)
                || (ts.isBindingElement(p) && p.name === n)
                || ((ts.isFunctionDeclaration(p) || ts.isClassDeclaration(p) || ts.isFunctionExpression(p)) && p.name === n));
            if (!skip) {
                const name = n.text;
                if (inner.has(name)) return;
                if (outerNames.has(name)) addFree(name, n);
                else if (name === "globalThis") markUnsupported(n);
                else if (BUILTIN_GLOBALS.has(name)) return;
                else if (name === "undefined" || name === "NaN" || name === "Infinity") return;
                else markUnsupported(n);
            }
            return;
        }
        if (ts.isBinaryExpression(n)) {
            const op = n.operatorToken.kind;
            if (n.operatorToken.kind >= ts.SyntaxKind.FirstAssignment && n.operatorToken.kind <= ts.SyntaxKind.LastAssignment) {
                if (ts.isIdentifier(n.left)) {
                    const name = n.left.text;
                    if (inner.has(name)) { /* local */ }
                    else if (outerNames.has(name)) { assigned.add(name); if (!freeNodes.has(name)) freeNodes.set(name, n.left); }
                    else markUnsupported(n);
                } else if (!ts.isPropertyAccessExpression(n.left) && !ts.isElementAccessExpression(n.left)) {
                    markUnsupported(n);   // destructuring would write multiple outer slots
                }
            }
            if (op === ts.SyntaxKind.PlusToken || op === ts.SyntaxKind.MinusToken || op === ts.SyntaxKind.AsteriskToken
                || op === ts.SyntaxKind.SlashToken || op === ts.SyntaxKind.PercentToken
                || op === ts.SyntaxKind.AsteriskAsteriskToken || op === ts.SyntaxKind.LessThanToken
                || op === ts.SyntaxKind.GreaterThanToken || op === ts.SyntaxKind.LessThanEqualsToken
                || op === ts.SyntaxKind.GreaterThanEqualsToken || op === ts.SyntaxKind.EqualsEqualsToken
                || op === ts.SyntaxKind.EqualsEqualsEqualsToken || op === ts.SyntaxKind.ExclamationEqualsToken
                || op === ts.SyntaxKind.ExclamationEqualsEqualsToken) native++;
        }
        if (ts.isPrefixUnaryExpression(n) || ts.isPostfixUnaryExpression(n)) {
            if (ts.isIdentifier(n.operand)) {
                const name = n.operand.text;
                if (!inner.has(name) && outerNames.has(name)) assigned.add(name);
            }
            if (n.operator === ts.SyntaxKind.PlusPlusToken || n.operator === ts.SyntaxKind.MinusMinusToken) native++;
        }
        if (ts.isNumericLiteral(n)) native += 0.5;
        if (ts.isPropertyAccessExpression(n)) {
            const isMath = ts.isIdentifier(n.expression) && n.expression.text === "Math";
            if (!isMath) boundary++;
        }
        if (ts.isElementAccessExpression(n)) boundary++;
        if (ts.isObjectLiteralExpression(n) || ts.isArrayLiteralExpression(n)) {
            /* Per-iteration object/array allocation inside a host->JS fragment
             * eventually hits a QuickJS GC during the nested call and corrupts
             * the guest realm (qz_destroy OOB). Strict split rejects it; the
             * whole-function path may still move the entire loop to interp. */
            if (!allowAlloc) { markUnsupported(n); return; }
            alloc = true;
            boundary += ts.isObjectLiteralExpression(n) ? 2 : 1;
        }
        if (ts.isStringLiteral(n) || ts.isNoSubstitutionTemplateLiteral(n) || ts.isTemplateExpression(n)) boundary++;
        if (ts.isTypeOfExpression(n)) boundary++;
        if (ts.isCallExpression(n)) {
            const callee = n.expression;
            if (ts.isIdentifier(callee)) {
                if (knownTop.has(callee.text)) topCall = true;
                else if (BUILTIN_GLOBALS.has(callee.text)) {
                    /* Builtins such as JSON.parse/String allocate result objects or
                     * strings. A per-iteration re-entrant call eventually GCs inside
                     * the guest and corrupts the realm; strict split keeps the loop
                     * in wasm, while whole-function interp remains safe. */
                    if (!allowAlloc) { markUnsupported(n); return; }
                    alloc = true; boundary += 2;
                } else topCall = true;   // outer/local function value: not safe across the boundary
            } else if (ts.isPropertyAccessExpression(callee)) {
                const base = callee.expression;
                if (ts.isIdentifier(base) && BUILTIN_GLOBALS.has(base.text)) {
                    if (base.text === "Math") boundary += 2;   // numeric, allocation-free
                    else if (!allowAlloc) { markUnsupported(n); return; }
                    else { alloc = true; boundary += 2; }
                } else boundary++;
            } else if (ts.isElementAccessExpression(callee)) {
                topCall = true;       // dynamic function value
            }
        }
        ts.forEachChild(n, walk);
    };
    for (const st of block.statements) walk(st);
    if (unsupported || topCall) return null;
    if (assigned.size !== 1) return null;
    const output = [...assigned][0];
    addFree(output);
    if (free.length > 4) return null;
    /* The interp_fn_value bridge passes every free variable on every call. Non-numeric
     * values (strings/objects/arrays) cross the wasm/JS boundary as tagged allocations
     * and exhaust the 64 MiB guest after a few hundred thousand iterations. Keep the
     * splitter's contract to scalar numbers; anything else stays in the wasm function. */
    let nonNumericFree = false;
    if (checker) {
        for (const [name, node] of freeNodes) {
            const t = checker.getTypeAtLocation(node);
            if (!t || !(t.flags & ts.TypeFlags.NumberLike)) {
                nonNumericFree = true;
                if (numericFreeOnly) return null;
            }
        }
    }
    const total = boundary + native;
    const ratio = total > 0 ? boundary / total : 0;
    if (boundary < 3 || native < 1 || (ratio < 0.4 && !(allowLowBoundary && boundary >= 4))) return null;
    return { boundary, native, free, output, alloc, nonNumericFree, score: ratio * total };
}

function splitInterpFragments(f, sf, counter, knownTop, checker) {
    if (!f || !f.name || !f.body || !ts.isBlock(f.body)) return [];
    const candidates = [];
    const visit = (n) => {
        if (!n) return;
        if (isLoop(n) && ts.isBlock(n.statement)) {
            const outer = new Set();
            collectOuter(f, n.statement, sf, outer);
            const a = analyzeBlock(n.statement, sf, outer, knownTop, checker);
            if (a) candidates.push({ block: n.statement, ...a });
        }
        ts.forEachChild(n, visit);
    };
    visit(f.body);
    if (!candidates.length) return [];
    candidates.sort((a, b) => b.score - a.score);
    const selected = [];
    for (const c of candidates) {
        const cs = c.block.getStart(sf), ce = c.block.end;
        const overlap = selected.some(s => {
            const ss = s.block.getStart(sf), se = s.block.end;
            return cs < se && ss < ce;
        });
        if (!overlap) selected.push(c);
    }
    selected.sort((a, b) => a.block.getStart(sf) - b.block.getStart(sf));
    return selected.map((best) => {
        let name;
        do { name = "__qzc_interp_frag_" + (counter.n++); } while (knownTop.has(name));
        const body = best.block.statements.map(st => stripTsTypes(st, sf)).join("\n");
        const src = `function ${name}(${best.free.join(", ")}) {\n${body}\nreturn ${best.output};\n}\n`;
        const js = ts.transpileModule(src, {
            compilerOptions: { target: ts.ScriptTarget.ES2020, module: ts.ModuleKind.None },
        }).outputText;
        const call = ts.factory.createCallExpression(
            ts.factory.createIdentifier(name), undefined,
            best.free.map(nm => ts.factory.createIdentifier(nm)));
        const assign = ts.factory.createBinaryExpression(
            ts.factory.createIdentifier(best.output), ts.SyntaxKind.EqualsToken, call);
        const stmt = ts.factory.createExpressionStatement(assign);
        stmt.pos = best.block.pos; stmt.end = best.block.end;
        best.block.statements.splice(0, best.block.statements.length, stmt);
        return { name, source: js, block: best.block, free: best.free, output: best.output, score: best.score };
    });
}

/* A loop that allocates objects/strings cannot use the per-iteration fragment
 * bridge safely: GC during the re-entrant call corrupts the guest realm. A
 * boundary-heavy loop with non-numeric free values has the same problem for a
 * different reason: the bridge only carries scalar numbers. Both stay in wasm
 * today, which pays the tagged/boundary tax on every access. Move the whole
 * function to bytecode instead, so the loop runs once per invocation rather
 * than crossing the wasm/host boundary per iteration. */
function wholeInterpFunctions(fns, sfFor, checker, knownTop) {
    const out = [];
    for (const f of fns) {
        if (!f.name || !f.body || !ts.isBlock(f.body)) continue;
        // A function already proven numeric (f64 fast path) has no boundary tax
        // to escape: its numeric literal arrays and Math.pow lower to wasm.
        // Do not round-trip it through bytecode just because the loop contains
        // array syntax that the fragment analyzer sees as a host boundary.
        if (funcMode(f, new Set(), knownTop) === "num") continue;
        const sf = sfFor(f);
        let hit = false;
        const visit = (n) => {
            if (!n || hit) return;
            if (isLoop(n) && ts.isBlock(n.statement)) {
                const outer = new Set();
                collectOuter(f, n.statement, sf, outer);
                const a = analyzeBlock(n.statement, sf, outer, knownTop, checker,
                    { allowAlloc: true, allowLoopControl: true, allowNestedDecls: true, allowLowBoundary: true, numericFreeOnly: false });
                /* A boundary-heavy loop with non-numeric free values cannot use
                 * the per-iteration fragment bridge (the splitter requires scalar
                 * numbers), but leaving it in tagged wasm pays the boundary tax
                 * on every access. Run the whole function in bytecode instead:
                 * one wasm->JS call per invocation, not per iteration. */
                if (a && (a.alloc || a.nonNumericFree)) hit = true;
            }
            ts.forEachChild(n, visit);
        };
        visit(f.body);
        if (hit) out.push(f.name.text);
    }
    return out;
}

module.exports = { splitInterpFragments, wholeInterpFunctions };
