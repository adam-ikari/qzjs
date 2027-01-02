// src/qzvm/aot/emit/pure-hoist.js — AST 自动判定纯度的循环不变调用外提
//
// 目的：让 M7 能把「循环体里调用纯函数、但参数在循环外恒定」的循环抽成 num 片段。
// 现状：isNumericExpr 把普通函数调当 tagged 硬边界 → validationWork(validate(good)) 0 fragment；
// 外提后循环体变纯 f64 → M7 抽 1 fragment（ops=5, carried=t）。
//
// 安全边界（保守，AST 自动判定，无人工标注）：
//   1. 只有 AST 验证为纯的函数才允许被外提；判定不依赖任何注释。
//   2. 只外提实参全为标识符、且这些标识符不在循环内声明/不被循环内赋值的调用。
//   3. 外提后的声明带显式 `: number` 注解 → buildNumericVars 无需 checker 即可判 numeric。
//   4. 调用点原位换成同名标识符，求值次数从 N 次降为 1 次——仅在第 1、2 条成立时语义等价。
// 纯度由 verifyPure 对 AST 自动判定：确定性、无副作用、不写形参/属性/模块状态、
// 无 throw/try/await/yield/new/delete、只调白名单纯函数。判定失败一律不外提。

const ts = require("typescript");

function withPos(node, src) {
    if (src) ts.setTextRange(node, src);
    return node;
}

function isLoop(st) {
    return st && (ts.isForStatement(st) || ts.isWhileStatement(st) || ts.isDoStatement(st));
}

function collectDeclared(n, out) {
    if (!n) return;
    if (ts.isVariableDeclaration(n) && ts.isIdentifier(n.name)) out.add(n.name.text);
    ts.forEachChild(n, (c) => collectDeclared(c, out));
}

/** 收集被写的名字：标识符赋值 + 属性/元素写（o.x = / o[i] = / o.x++ 等）。
 *  属性写必须算——否则 readX(o) 在循环里外提后看不到 o.x 的逐轮变化。 */
function collectMutated(n, out) {
    if (!n) return;
    if (ts.isBinaryExpression(n) && n.operatorToken && ts.isAssignmentOperator(n.operatorToken.kind)) {
        const l = n.left;
        if (ts.isIdentifier(l)) out.add(l.text);
        else if (ts.isPropertyAccessExpression(l) && ts.isIdentifier(l.expression)) out.add(l.expression.text);
        else if (ts.isElementAccessExpression(l) && ts.isIdentifier(l.expression)) out.add(l.expression.text);
    }
    if ((ts.isPrefixUnaryExpression(n) || ts.isPostfixUnaryExpression(n))
        && (n.operator === ts.SyntaxKind.PlusPlusToken || n.operator === ts.SyntaxKind.MinusMinusToken)) {
        const o = n.operand;
        if (ts.isIdentifier(o)) out.add(o.text);
        else if (ts.isPropertyAccessExpression(o) && ts.isIdentifier(o.expression)) out.add(o.expression.text);
        else if (ts.isElementAccessExpression(o) && ts.isIdentifier(o.expression)) out.add(o.expression.text);
    }
    if (n.kind === ts.SyntaxKind.DeleteKeyword) { /* delete 由 verifyPure 拒绝 */ }
    ts.forEachChild(n, (c) => collectMutated(c, out));
}

// 允许在「已证明纯」函数体内出现的调用：无副作用字符串方法 + Math.*。
// 其余调用（含未知函数、new、宿主 API）一律拒绝，避免标注说谎造成静默错值。
const PURE_METHODS = new Set(["indexOf", "lastIndexOf", "slice", "substring", "substr",
    "charAt", "charCodeAt", "startsWith", "endsWith", "includes", "toLowerCase", "toUpperCase",
    "trim", "split", "concat", "toString"]);
// Math.random 非确定性 → 外提会把每轮不同值变成同一个，禁止。
const PURE_MATH = new Set(["sqrt", "abs", "floor", "ceil", "trunc", "round", "pow", "min", "max",
    "log", "log2", "log10", "exp", "sin", "cos", "tan", "asin", "acos", "atan", "atan2",
    "sign", "cbrt", "hypot", "fround", "clz32"]);

/** 保守纯度验证：仅当 AST 确认函数确属纯函数时才参与外提。
 *  mutableMods 是模块级可变名集合；读它也不算纯——循环里逐轮变化的值外提后会静默错值。 */
function verifyPure(fn, mutableMods = new Set(), allowedCalls = new Set(), extraLocals = new Set()) {
    // 返回类型必须是显式 number：外提声明是 : number，函数返回非 number 会被当 f64 静默错值。
    if (!fn.type || fn.type.kind !== ts.SyntaxKind.NumberKeyword) return false;
    if (fn.asteriskToken || (fn.modifiers && fn.modifiers.some(m => m.kind === ts.SyntaxKind.AsyncKeyword))) return false;
    // 允许写的名字 = 本函数内声明的局部变量（不含形参、不含模块级变量）
    const locals = new Set();
    const collectLocals = (n) => {
        if (!n) return;
        if (ts.isVariableDeclaration(n) && ts.isIdentifier(n.name)) locals.add(n.name.text);
        ts.forEachChild(n, collectLocals);
    };
    if (fn.body) collectLocals(fn.body);
    for (const nm of extraLocals) locals.add(nm);
    const params = new Set();
    for (const p of fn.parameters || []) if (ts.isIdentifier(p.name)) params.add(p.name.text);
    let ok = true;
    const walk = (n) => {
        if (!ok || !n) return;
        if (n.kind === ts.SyntaxKind.NewExpression || n.kind === ts.SyntaxKind.AwaitExpression
            || n.kind === ts.SyntaxKind.YieldExpression || n.kind === ts.SyntaxKind.DeleteExpression
            || n.kind === ts.SyntaxKind.ThrowStatement || n.kind === ts.SyntaxKind.TryStatement) { ok = false; return; }
        if (ts.isBinaryExpression(n) && n.operatorToken && ts.isAssignmentOperator(n.operatorToken.kind)) {
            // 只允许写本函数内声明的局部 let/const；写形参 / 属性 / 元素 / 模块变量都拒绝。
            const l = n.left;
            const isLocal = ts.isIdentifier(l) && locals.has(l.text);
            if (!isLocal) { ok = false; return; }
        }
        if ((ts.isPrefixUnaryExpression(n) || ts.isPostfixUnaryExpression(n))
            && (n.operator === ts.SyntaxKind.PlusPlusToken || n.operator === ts.SyntaxKind.MinusMinusToken)) { ok = false; return; }
        if (ts.isCallExpression(n)) {
            const c = n.expression;
            const pure = (ts.isPropertyAccessExpression(c) && ts.isIdentifier(c.expression)
                    && c.expression.text === "Math" && PURE_MATH.has(c.name.text))
                 || (ts.isPropertyAccessExpression(c) && PURE_METHODS.has(c.name.text))
                 || (ts.isIdentifier(c) && allowedCalls.has(c.text));   // 已被证明纯的模块内函数
            if (!pure) { ok = false; return; }
        }
        // 模块级可变名出现在值位置 = 读共享状态；局部同名与形参同名不在此列。
        if (ts.isIdentifier(n) && mutableMods.has(n.text) && !locals.has(n.text) && !params.has(n.text)) {
            ok = false; return;
        }
        // 属性名、声明名、形参名不是「读」：跳过，避免 o.counter 被当成模块变量 counter。
        if (ts.isPropertyAccessExpression(n)) { walk(n.expression); return; }
        if (ts.isVariableDeclaration(n)) { if (n.initializer) walk(n.initializer); return; }
        if (ts.isPropertyAssignment(n)) { walk(n.initializer); return; }
        if (ts.isParameter(n)) return;
        ts.forEachChild(n, walk);
    };
    if (fn.body) walk(fn.body);
    return ok;
}

/** 收集函数体内 const 且初值为字面量的声明（可作循环不变实参）。
 *  不依赖 n.parent（ts.createProgram 的 AST 无 parent 指针），从 VariableStatement 往下取 flags。 */
function collectConstLiterals(body, out) {
    if (!body) return;
    const addList = (list) => {
        if (!(list.flags & ts.NodeFlags.Const)) return;
        for (const d of list.declarations) {
            if (ts.isIdentifier(d.name) && d.initializer
                && (ts.isObjectLiteralExpression(d.initializer)
                    || ts.isArrayLiteralExpression(d.initializer) || ts.isLiteralExpression(d.initializer))) {
                out.set(d.name.text, d);
            }
        }
    };
    const walk = (n) => {
        if (!n) return;
        if (ts.isVariableStatement(n)) addList(n.declarationList);
        ts.forEachChild(n, walk);
    };
    walk(body);
}

/** 收集循环体里满足外提条件的调用节点。 */
function collectHoistable(root, pureNames, constLits, fnMutated, out) {
    if (!root) return;
    if (ts.isCallExpression(root) && ts.isIdentifier(root.expression) && pureNames.has(root.expression.text)
        && root.arguments.length > 0
        && root.arguments.every((a) => ts.isIdentifier(a) && constLits.has(a.text) && !fnMutated.has(a.text))) {
        out.push(root);
        return; // 调用内部不再递归（纯函数无嵌套调用语义可提）
    }
    ts.forEachChild(root, (c) => collectHoistable(c, pureNames, constLits, fnMutated, out));
}

function makeHoistDecl(name, call, src) {
    const numType = () => withPos(ts.factory.createKeywordTypeNode(ts.SyntaxKind.NumberKeyword), src);
    const decl = withPos(ts.factory.createVariableDeclaration(
        withPos(ts.factory.createIdentifier(name), src), undefined, numType(), call), src);
    const list = withPos(ts.factory.createVariableDeclarationList([decl], ts.NodeFlags.Const), src);
    return withPos(ts.factory.createVariableStatement(undefined, list), src);
}

/** 把循环里的调用原位换成外提变量名（ts.transform 逐节点重建，避免手写 update 漏节点类型）。 */
function replaceCalls(loop, mapping, sf) {
    const tr = (ctx) => (node) => {
        if (ts.isCallExpression(node) && ts.isIdentifier(node.expression)) {
            const key = node.expression.text + "(" + node.arguments.map((a) => a.getText(sf)).join(",") + ")";
            if (mapping.has(key)) return withPos(ts.factory.createIdentifier(mapping.get(key)), node);
        }
        return ts.visitEachChild(node, tr(ctx), ctx);
    };
    return ts.transform(loop, [tr]).transformed[0];
}

/**
 * 对一组顶层函数做 LICM 变换（原地替换 fns 数组里的函数节点）。
 * @param fns Array<ts.FunctionDeclaration>  compileTS 收集的顶层函数
 * @param fnSf Map<node, SourceFile>          函数节点 → 所属源文件
 * @returns {hoisted: number}                外提次数（诊断用）
 */
function hoistPureCalls(fns, fnSf, mutableMods = new Set()) {
    // 不动点：先收只调白名单的纯函数，再逐轮收「只调已证明纯函数」的函数。
    // 递归/互递归不会被收（自身不在已证明集合里），保守拒绝。
    const pureNames = new Set();
    for (const f of fns) if (f.name && verifyPure(f, mutableMods)) pureNames.add(f.name.text);
    let grew = true;
    while (grew) {
        grew = false;
        for (const f of fns) {
            if (!f.name || pureNames.has(f.name.text)) continue;
            if (verifyPure(f, mutableMods, pureNames)) { pureNames.add(f.name.text); grew = true; }
        }
    }
    if (!pureNames.size) return { hoisted: 0 };

    let counter = 0, hoisted = 0;
    const ctx = { sf: null, constLits: new Map(), fnMutated: new Set() };

    const rewriteBlock = (block) => {
        const out = [];
        for (const st of block.statements) {
            if (isLoop(st)) {
                const calls = [];
                collectHoistable(st.statement || st, pureNames, ctx.constLits, ctx.fnMutated, calls);
                const mapping = new Map();
                const hoists = [];
                for (const call of calls) {
                    const key = call.expression.text + "(" + call.arguments.map((a) => a.getText(ctx.sf)).join(",") + ")";
                    if (mapping.has(key)) continue;
                    const name = "__licm_" + (counter++);
                    mapping.set(key, name);
                    hoists.push(makeHoistDecl(name, call, st));
                    hoisted++;
                }
                if (hoists.length) {
                    out.push(...hoists, replaceCalls(st, mapping, ctx.sf));
                } else {
                    out.push(st);
                }
                continue;
            }
            if (ts.isBlock(st)) { out.push(rewriteBlock(st)); continue; }
            out.push(st);
        }
        return withPos(ts.factory.updateBlock(block, out), block);
    };

    for (let k = 0; k < fns.length; k++) {
        const fn = fns[k];
        if (!fn.body || pureNames.has(fn.name && fn.name.text)) continue;
        ctx.sf = fnSf.get(fn);
        if (!ctx.sf) continue;
        ctx.constLits = new Map();
        ctx.fnMutated = new Set();
        collectConstLiterals(fn.body, ctx.constLits);
        collectMutated(fn.body, ctx.fnMutated);
        const before = hoisted;
        const newBody = rewriteBlock(fn.body);
        if (hoisted !== before) {
            fns[k] = ts.factory.updateFunctionDeclaration(
                fn, fn.modifiers, fn.asteriskToken, fn.name, fn.typeParameters,
                fn.parameters, fn.type, newBody);
        }
    }
    return { hoisted };
}

/** 收集函数体内可作循环不变实参的 const 标量字面量。 */
function collectScalarConsts(body, out, sf) {
    const walk = (n) => {
        if (!n) return;
        if (ts.isVariableStatement(n) && (n.declarationList.flags & ts.NodeFlags.Const)) {
            for (const d of n.declarationList.declarations) {
                if (ts.isIdentifier(d.name) && d.initializer
                    && (ts.isStringLiteral(d.initializer) || ts.isNoSubstitutionTemplateLiteral(d.initializer)
                        || ts.isNumericLiteral(d.initializer))) {
                    out.set(d.name.text, { init: d.initializer, pos: d.getStart(sf) });
                }
            }
        }
        ts.forEachChild(n, walk);
    };
    walk(body);
}

const BUILTIN_GLOBALS_SHADOW = new Set(["JSON", "Object", "String", "Number", "parseInt", "parseFloat"]);
/* 纯内建调用表：值表示返回值是否为新对象/数组（需要只读逃逸检查）。 */
const PURE_BUILTIN_CALLS = new Map([
    ["JSON.parse", true],
    ["JSON.stringify", false],
    ["String.fromCharCode", false],
    ["Number.isFinite", false],
    ["Number.isInteger", false],
    ["Number.isNaN", false],
    ["parseInt", false],
    ["parseFloat", false],
]);

/* One AST walk per SourceFile per pass; previously every function in the file
 * re-walked the whole file. Cache is per pass (AST is transformed in between). */
function builtinShadowsFor(sf, cache) {
    let out = cache.get(sf);
    if (!out) {
        out = new Set();
        collectShadowedGlobals(sf, out, BUILTIN_GLOBALS_SHADOW);
        cache.set(sf, out);
    }
    return out;
}

function collectShadowedGlobals(n, out, names) {
    if (n === undefined) return;
    const add = (name) => { if (name && ts.isIdentifier(name) && names.has(name.text)) out.add(name.text); };
    if (ts.isParameter(n)) add(n.name);
    if (ts.isVariableDeclaration(n) || ts.isFunctionDeclaration(n) || ts.isClassDeclaration(n)) add(n.name);
    if (ts.isBinaryExpression(n) && n.operatorToken && ts.isAssignmentOperator(n.operatorToken.kind)) {
        if (ts.isIdentifier(n.left) && names.has(n.left.text)) out.add(n.left.text);
        if (ts.isPropertyAccessExpression(n.left) && ts.isIdentifier(n.left.expression)
            && names.has(n.left.expression.text)) out.add(n.left.expression.text);
    }
    ts.forEachChild(n, (c) => collectShadowedGlobals(c, out, names));
}

function pureBuiltinCall(call, constLits, loopStart, sf) {
    if (!ts.isCallExpression(call)) return null;
    const callee = call.expression;
    let key = null;
    if (ts.isIdentifier(callee) && (callee.text === "parseInt" || callee.text === "parseFloat")) {
        key = callee.text;
    } else if (ts.isPropertyAccessExpression(callee) && ts.isIdentifier(callee.expression)) {
        key = callee.expression.text + "." + callee.name.text;
    }
    if (!key || !PURE_BUILTIN_CALLS.has(key)) return null;
    // JSON.parse 必须是编译期可解析的字符串；其余调用只接受标量常量参数，
    // 避免把带 getter/副作用的 const 对象外提。
    const argValues = [];
    for (const a of call.arguments) {
        if (ts.isStringLiteral(a) || ts.isNoSubstitutionTemplateLiteral(a)) argValues.push({ kind: "string", text: a.text });
        else if (ts.isNumericLiteral(a)) argValues.push({ kind: "number", text: a.text });
        else if (a.kind === ts.SyntaxKind.TrueKeyword || a.kind === ts.SyntaxKind.FalseKeyword) argValues.push({ kind: "bool" });
        else if (a.kind === ts.SyntaxKind.NullKeyword) argValues.push({ kind: "null" });
        else if (ts.isIdentifier(a) && constLits.has(a.text)
            && constLits.get(a.text).pos < loopStart) {
            const init = constLits.get(a.text).init;
            if (ts.isStringLiteral(init) || ts.isNoSubstitutionTemplateLiteral(init)) argValues.push({ kind: "string", text: init.text });
            else if (ts.isNumericLiteral(init)) argValues.push({ kind: "number", text: init.text });
            else return null;
        } else return null;
    }
    if (key === "JSON.parse") {
        if (argValues.length !== 1 || argValues[0].kind !== "string") return null;
        try { JSON.parse(argValues[0].text); } catch (_) { return null; }
    }
    return { key, objectResult: PURE_BUILTIN_CALLS.get(key) };
}

function callRoot(n, name) {
    while (n && (ts.isPropertyAccessExpression(n) || ts.isElementAccessExpression(n))) n = n.expression;
    return ts.isIdentifier(n) && n.text === name;
}

/** 结果对象只允许作为属性读取的基名出现，且整条写链不能以它为根。 */
function resultEscapesOrMutated(root, name) {
    let bad = false;
    const walk = (n, parent, write) => {
        if (!n || bad) return;
        if (ts.isBinaryExpression(n) && n.operatorToken && ts.isAssignmentOperator(n.operatorToken.kind)) {
            walk(n.left, n, true); walk(n.right, n, false); return;
        }
        if ((ts.isPrefixUnaryExpression(n) || ts.isPostfixUnaryExpression(n))
            && (n.operator === ts.SyntaxKind.PlusPlusToken || n.operator === ts.SyntaxKind.MinusMinusToken)) {
            walk(n.operand, n, true); return;
        }
        if (ts.isDeleteExpression(n)) { walk(n.expression, n, true); return; }
        if (ts.isCallExpression(n) && callRoot(n.expression, name)) { bad = true; return; }
        if (ts.isIdentifier(n) && n.text === name) {
            if (parent && ((ts.isVariableDeclaration(parent) && parent.name === n)
                || (ts.isParameter(parent) && parent.name === n))) return;
            const readBase = parent && ((ts.isPropertyAccessExpression(parent) && parent.expression === n)
                || (ts.isElementAccessExpression(parent) && parent.expression === n));
            if (!readBase || write) bad = true;
            return;
        }
        ts.forEachChild(n, (c) => walk(c, n, write));
    };
    walk(root, null, false);
    return bad;
}


function jsonParseConst(call, constLits, before, sf) {
    if (!ts.isCallExpression(call) || !ts.isPropertyAccessExpression(call.expression)
        || call.expression.name.text !== "parse"
        || !ts.isIdentifier(call.expression.expression)
        || call.expression.expression.text !== "JSON"
        || call.arguments.length !== 1) return null;
    const a = call.arguments[0];
    if (ts.isStringLiteral(a) || ts.isNoSubstitutionTemplateLiteral(a)) return a.text;
    if (ts.isIdentifier(a) && constLits.has(a.text)) {
        const e = constLits.get(a.text);
        if (e.pos < before && (ts.isStringLiteral(e.init) || ts.isNoSubstitutionTemplateLiteral(e.init))) return e.init.text;
    }
    return null;
}

function chainValue(root, id) {
    let value = root, node = id;
    for (;;) {
        const p = node.parent;
        if (!p) break;
        if (ts.isPropertyAccessExpression(p) && p.expression === node && !p.questionDotToken) {
            if (value === null || value === undefined) return { bad: true };
            const key = p.name.text;
            if (key !== "length" && (typeof value !== "object" || value === null)) {
                // JSON 标量只有 length 是稳定纯属性；其他属性一律不猜。
                if (typeof value !== "string") return { bad: true };
            }
            try { value = value[key]; } catch (_) { return { bad: true }; }
            node = p;
            continue;
        }
        if (ts.isElementAccessExpression(p) && p.expression === node && !p.questionDotToken) {
            const a = p.argumentExpression;
            let key = null;
            if (ts.isStringLiteral(a) || ts.isNoSubstitutionTemplateLiteral(a)) key = a.text;
            else if (ts.isNumericLiteral(a)) key = Number(a.text);
            else return { bad: true };
            if (value === null || value === undefined) return { bad: true };
            try { value = value[key]; } catch (_) { return { bad: true }; }
            node = p;
            continue;
        }
        break;
    }
    return { value, top: node };
}

function readContext(top) {
    const p = top.parent;
    if (!p) return true;
    if (ts.isBinaryExpression(p) && p.left === top && p.operatorToken
        && p.operatorToken.kind >= ts.SyntaxKind.FirstAssignment && p.operatorToken.kind <= ts.SyntaxKind.LastAssignment) return false;
    if ((ts.isPrefixUnaryExpression(p) || ts.isPostfixUnaryExpression(p)) && p.operand === top) return false;
    if (ts.isDeleteExpression(p) && p.expression === top) return false;
    if ((ts.isCallExpression(p) || ts.isNewExpression(p)) && p.expression === top) return false;
    if ((ts.isPropertyAccessExpression(p) || ts.isElementAccessExpression(p)) && p.expression === top) return false;
    if (ts.isForInStatement(p) || ts.isForOfStatement(p)) return false;
    return true;
}

function primitiveLiteral(value) {
    if (value === null) return ts.factory.createNull();
    if (value === true || value === false) return value ? ts.factory.createTrue() : ts.factory.createFalse();
    if (typeof value === "string") return ts.factory.createStringLiteral(value);
    if (typeof value === "number") {
        if (!Number.isFinite(value) || Object.is(value, -0)) return null;
        const n = Math.abs(value);
        const lit = ts.factory.createNumericLiteral(String(n));
        return value < 0 ? ts.factory.createPrefixUnaryExpression(ts.SyntaxKind.MinusToken, lit) : lit;
    }
    return null;
}

function identifierReferenced(n, parent) {
    if (ts.isVariableDeclaration(parent) && parent.name === n) return false;
    if (ts.isParameter(parent)) return false;
    if (ts.isPropertyAccessExpression(parent) && parent.name === n) return false;
    if (ts.isPropertyAssignment(parent) && parent.name === n) return false;
    if (ts.isBindingElement(parent) && parent.name === n) return false;
    if ((ts.isFunctionDeclaration(parent) || ts.isClassDeclaration(parent)) && parent.name === n) return false;
    return true;
}


/** 删除只被 JSON 常量折叠消耗掉的 const 字符串/数字声明；它们没有副作用。 */
function removeUnusedConstLiterals(fn) {
    let removed = 0;
    if (!fn.body) return removed;
    const candidates = [];
    const visit = (n) => {
        if (!n) return;
        if (ts.isVariableStatement(n) && (n.declarationList.flags & ts.NodeFlags.Const)
            && n.declarationList.declarations.length === 1) {
            const d = n.declarationList.declarations[0];
            if (ts.isIdentifier(d.name) && d.initializer
                && (ts.isStringLiteral(d.initializer) || ts.isNumericLiteral(d.initializer)
                    || ts.isNoSubstitutionTemplateLiteral(d.initializer))
                && n.parent && ts.isBlock(n.parent)) candidates.push({ st: n, d });
        }
        ts.forEachChild(n, visit);
    };
    visit(fn.body);
    for (const { st, d } of candidates) {
        const name = d.name.text;
        let refs = 0;
        const walk = (n) => {
            if (!n) return;
            if (ts.isIdentifier(n) && n.text === name && !(n.parent === d && n === d.name)) refs++;
            ts.forEachChild(n, walk);
        };
        walk(fn.body);
        if (refs) continue;
        const p = st.parent;
        const i = p ? p.statements.indexOf(st) : -1;
        if (i >= 0) { p.statements.splice(i, 1); removed++; }
    }
    return removed;
}

/** 同名局部声明在不同作用域重复（块内 let t 遮蔽外层 t）时，
 *  当前的 num 发射路径处理不完善；这类函数保守地不做标量改写。 */
function hasShadowedDeclNames(fn) {
    const seen = new Set();
    let dup = false;
    const add = (name) => {
        if (!name || dup) return;
        if (seen.has(name)) dup = true;
        else seen.add(name);
    };
    const walk = (n) => {
        if (!n || dup) return;
        if (ts.isVariableDeclaration(n) && ts.isIdentifier(n.name)) add(n.name.text);
        if (ts.isParameter(n) && ts.isIdentifier(n.name)) add(n.name.text);
        ts.forEachChild(n, walk);
    };
    walk(fn);
    return dup;
}

function containsClassLike(n) {
    let hit = false;
    const walk = (x) => {
        if (hit || !x) return;
        if (ts.isClassDeclaration(x) || ts.isClassExpression(x)) { hit = true; return; }
        ts.forEachChild(x, walk);
    };
    walk(n);
    return hit;
}

function foldConstJsonReads(fns, fnSf) {
    let folded = 0;
    const shadowCache = new Map();
    for (let k = 0; k < fns.length; k++) {
        const fn = fns[k];
        if (!fn.name || !fn.body) continue;
        const sf = fnSf.get(fn);
        if (!sf) continue;
        if (fn.name.text === "__module_init") continue;
        // 类体判定依赖原有 parent/声明关系；JSON 折叠只处理普通函数，避免改动类 AST。
        if (containsClassLike(fn)) continue;
        if (hasShadowedDeclNames(fn)) continue;
        ts.setParentRecursive(fn, false);
        if (builtinShadowsFor(sf, shadowCache).has("JSON")) continue;
        const constLits = new Map();
        collectScalarConsts(fn.body, constLits, sf);
        const declarations = [];
        const visit = (n) => {
            if (!n) return;
            if (ts.isVariableStatement(n) && (n.declarationList.flags & ts.NodeFlags.Const)
                && n.declarationList.declarations.length === 1) {
                const d = n.declarationList.declarations[0];
                if (ts.isIdentifier(d.name) && d.initializer) declarations.push({ st: n, d });
            }
            ts.forEachChild(n, visit);
        };
        visit(fn.body);

        const replacements = new Map();
        const removals = new Set();
        for (const { st, d } of declarations) {
            const localRepl = new Map();
            const name = d.name.text;
            const text = jsonParseConst(d.initializer, constLits, d.getStart(sf), sf);
            if (text === null) continue;
            let value;
            try { value = JSON.parse(text); } catch (_) { continue; }
            // 只处理直接位于 block 里的声明，避免 for 初始化器等无法安全删除的位置。
            if (!st.parent || !ts.isBlock(st.parent)) continue;
            let unsafe = false, nested = false;
            const uses = [];
            const scan = (n, insideNested) => {
                if (!n || unsafe) return;
                if (n !== fn.body && ts.isFunctionLike(n)) { nested = insideNested || true; if (insideNested) { unsafe = true; return; } }
                if (ts.isIdentifier(n) && n.text === name) {
                    const p = n.parent;
                    if (p === d) { /* declaration name */ }
                    else if (identifierReferenced(n, p)) {
                        if (insideNested) { unsafe = true; return; }
                        uses.push(n);
                    }
                }
                ts.forEachChild(n, (c) => scan(c, insideNested || (n !== fn.body && ts.isFunctionLike(n))));
            };
            scan(fn.body, false);
            // 同名声明/参数会改变引用绑定，直接放弃。
            const shadowed = (root) => {
                let hit = false;
                const walk = (n) => {
                    if (!n || hit) return;
                    if (n !== d && ((ts.isVariableDeclaration(n) && ts.isIdentifier(n.name) && n.name.text === name)
                        || (ts.isParameter(n) && ts.isIdentifier(n.name) && n.name.text === name)
                        || (n !== fn && ts.isFunctionDeclaration(n) && n.name && n.name.text === name))) { hit = true; return; }
                    ts.forEachChild(n, walk);
                };
                walk(root);
                return hit;
            };
            if (nested || shadowed(fn.body)) continue;
            for (const use of uses) {
                const r = chainValue(value, use);
                if (!r || r.bad || r.value === undefined) { unsafe = true; break; }
                if (!readContext(r.top)) { unsafe = true; break; }
                const lit = primitiveLiteral(r.value);
                if (!lit || !canReplace(r.top)) { unsafe = true; break; }
                localRepl.set(r.top, lit);
            }
            if (unsafe) { continue; }
            for (const [n, v] of localRepl) replacements.set(n, v);
            removals.add(st);
            folded++;
        }
        if (!removals.size) continue;
        let applied = true;
        for (const [n, v] of replacements) if (!replaceNode(n, v)) { applied = false; break; }
        if (!applied) continue;
        for (const st of removals) {
            const p = st.parent;
            if (p && ts.isBlock(p)) {
                const i = p.statements.indexOf(st);
                if (i >= 0) p.statements.splice(i, 1);
            }
        }
        removeUnusedConstLiterals(fn);
        fn.__qzcAstRewritten = true;
    }
    return { folded };
}

function replaceNode(top, lit) {
    const p = top.parent;
    if (!p) return false;
    if (ts.isBinaryExpression(p)) {
        if (p.left === top) p.left = lit;
        else if (p.right === top) p.right = lit;
        else return false;
    } else if ((ts.isVariableDeclaration(p) && p.initializer === top)
        || (ts.isPropertyAssignment(p) && p.initializer === top)) {
        p.initializer = lit;
    } else if (ts.isParenthesizedExpression(p) && p.expression === top) {
        p.expression = lit;
    } else if (ts.isExpressionStatement(p) && p.expression === top) {
        p.expression = lit;
    } else if ((ts.isPropertyAccessExpression(p) || ts.isElementAccessExpression(p)) && p.expression === top) {
        p.expression = lit;
    } else if (ts.isReturnStatement(p) && p.expression === top) {
        p.expression = lit;
    } else if (ts.isCallExpression(p)) {
        if (p.expression === top) p.expression = lit;
        else {
            const i = p.arguments.indexOf(top);
            if (i < 0) return false;
            p.arguments[i] = lit;
        }
    } else return false;
    lit.parent = p;
    return true;
}

function canReplace(top) {
    const p = top.parent;
    if (!p) return false;
    if (ts.isBinaryExpression(p)) return p.left === top || p.right === top;
    if (ts.isVariableDeclaration(p) || ts.isPropertyAssignment(p)) return p.initializer === top;
    if (ts.isParenthesizedExpression(p) || ts.isExpressionStatement(p)) return p.expression === top;
    if (ts.isPropertyAccessExpression(p) || ts.isElementAccessExpression(p)) return p.expression === top;
    if (ts.isReturnStatement(p)) return p.expression === top;
    if (ts.isCallExpression(p)) return p.expression === top || p.arguments.indexOf(top) >= 0;
    return false;
}

function pureScalarExpr(n) {
    if (!n) return false;
    if (ts.isStringLiteral(n) || ts.isNoSubstitutionTemplateLiteral(n) || ts.isNumericLiteral(n)) return true;
    if (n.kind === ts.SyntaxKind.TrueKeyword || n.kind === ts.SyntaxKind.FalseKeyword
        || n.kind === ts.SyntaxKind.NullKeyword) return true;
    if (ts.isIdentifier(n)) return true;
    if (ts.isParenthesizedExpression(n)) return pureScalarExpr(n.expression);
    if (ts.isBinaryExpression(n)) {
        const op = n.operatorToken.kind;
        if (op >= ts.SyntaxKind.FirstAssignment && op <= ts.SyntaxKind.LastAssignment) return false;
        return pureScalarExpr(n.left) && pureScalarExpr(n.right);
    }
    if (ts.isPrefixUnaryExpression(n)) return pureScalarExpr(n.operand);
    if (ts.isPostfixUnaryExpression(n)) return pureScalarExpr(n.operand);
    if (ts.isConditionalExpression(n)) {
        return pureScalarExpr(n.condition) && pureScalarExpr(n.whenTrue) && pureScalarExpr(n.whenFalse);
    }
    return false;
}

function collectExprNames(n, out) {
    if (!n) return;
    if (ts.isIdentifier(n)) {
        const p = n.parent;
        if (!(p && ((ts.isPropertyAccessExpression(p) && p.name === n)
            || (ts.isPropertyAssignment(p) && p.name === n)
            || (ts.isVariableDeclaration(p) && p.name === n)
            || (ts.isParameter(p) && p.name === n)))) out.add(n.text);
        return;
    }
    ts.forEachChild(n, (c) => collectExprNames(c, out));
}

function blockWrites(body, names) {
    let hit = false;
    const walk = (n) => {
        if (!n || hit) return;
        if (ts.isBinaryExpression(n) && n.operatorToken && ts.isAssignmentOperator(n.operatorToken.kind)
            && ts.isIdentifier(n.left) && names.has(n.left.text)) { hit = true; return; }
        if ((ts.isPrefixUnaryExpression(n) || ts.isPostfixUnaryExpression(n))
            && (n.operator === ts.SyntaxKind.PlusPlusToken || n.operator === ts.SyntaxKind.MinusMinusToken)
            && ts.isIdentifier(n.operand) && names.has(n.operand.text)) { hit = true; return; }
        ts.forEachChild(n, walk);
    };
    walk(body);
    return hit;
}

function blockHasCall(body) {
    let hit = false;
    const walk = (n) => {
        if (!n || hit) return;
        if (ts.isCallExpression(n) || ts.isNewExpression(n)) { hit = true; return; }
        ts.forEachChild(n, walk);
    };
    walk(body);
    return hit;
}

/**
 * 把循环体内只做静态属性读取的局部对象字面量替换成字段表达式。
 * 这消除每轮对象分配和 property_get，让 qzc 选择数值 wasm 路径。
 * 保守条件：字段初值纯标量表达式、字段只读且每个字段只出现一次、初值变量
 * 不在同一 block 内被写。字符串字段的 .length 直接折叠成数字。
 */
function scalarizeLocalObjects(fns, fnSf) {
    let scalarized = 0;
    for (let k = 0; k < fns.length; k++) {
        const fn = fns[k];
        if (!fn.body || !fn.name) continue;
        const sf = fnSf.get(fn);
        if (!sf) continue;
        if (fn.name.text === "__module_init") continue;
        if (containsClassLike(fn)) continue;
        if (hasShadowedDeclNames(fn)) continue;
        ts.setParentRecursive(fn, false);
        const candidates = [];
        const visit = (n) => {
            if (!n) return;
            if (ts.isVariableStatement(n) && (n.declarationList.flags & ts.NodeFlags.Const)
                && n.declarationList.declarations.length === 1) {
                const d = n.declarationList.declarations[0];
                if (ts.isIdentifier(d.name) && d.initializer && ts.isObjectLiteralExpression(d.initializer)) {
                    candidates.push({ st: n, d });
                }
            }
            ts.forEachChild(n, visit);
        };
        visit(fn.body);

        const replacements = new Map();
        const removals = new Set();
        for (const { st, d } of candidates) {
            if (!st.parent || !ts.isBlock(st.parent)) continue;
            const name = d.name.text;
            const obj = d.initializer;
            const fields = new Map();
            let ok = true;
            for (const prop of obj.properties) {
                if (!ts.isPropertyAssignment(prop) || !ts.isIdentifier(prop.name)
                    || !pureScalarExpr(prop.initializer)) { ok = false; break; }
                fields.set(prop.name.text, prop.initializer);
            }
            if (!ok || !fields.size) continue;
            const free = new Set();
            for (const init of fields.values()) collectExprNames(init, free);
            if (blockWrites(st.parent, free)) continue;
            /* A call can mutate a captured object/let behind our back.  The
             * field values are snapshots; do not scalarize across calls. */
            if (free.size && blockHasCall(st.parent)) continue;
            let unsafe = false;
            const uses = [];
            const scan = (n, insideNested) => {
                if (!n || unsafe) return;
                if (n !== fn.body && ts.isFunctionLike(n)) {
                    if (insideNested) { unsafe = true; return; }
                }
                if (ts.isIdentifier(n) && n.text === name) {
                    const p = n.parent;
                    if (p !== d && identifierReferenced(n, p)) {
                        if (insideNested) { unsafe = true; return; }
                        uses.push(n);
                    }
                }
                ts.forEachChild(n, (c) => scan(c, insideNested || (n !== fn.body && ts.isFunctionLike(n))));
            };
            scan(fn.body, false);
            const used = new Set();
            const localRepl = new Map();
            for (const use of uses) {
                let leaf = use;
                const p = leaf.parent;
                if (!p || !(ts.isPropertyAccessExpression(p) || ts.isElementAccessExpression(p))
                    || p.expression !== leaf || p.questionDotToken) { unsafe = true; break; }
                let key = null;
                if (ts.isPropertyAccessExpression(p)) key = p.name.text;
                else {
                    const a = p.argumentExpression;
                    if (ts.isStringLiteral(a) || ts.isNoSubstitutionTemplateLiteral(a)) key = a.text;
                    else if (ts.isNumericLiteral(a)) key = a.text;
                    else { unsafe = true; break; }
                }
                const init = fields.get(key);
                if (!init || used.has(key)) { unsafe = true; break; }
                used.add(key);
                leaf = p;
                const outer = leaf.parent;
                if (outer && ts.isPropertyAccessExpression(outer) && outer.expression === leaf
                    && outer.name.text === "length" && ts.isStringLiteral(init)) {
                    leaf = outer;
                }
                if (!readContext(leaf)) { unsafe = true; break; }
                let value = init;
                if (leaf !== p && ts.isStringLiteral(init)) {
                    value = ts.factory.createNumericLiteral(String(init.text.length));
                } else {
                    value = init;
                }
                localRepl.set(leaf, value);
            }
            if (unsafe || !localRepl.size) continue;
            for (const [n, v] of localRepl) replacements.set(n, v);
            removals.add(st);
            scalarized++;
        }
        if (!removals.size) continue;
        let applied = true;
        for (const [n, v] of replacements) if (!replaceNode(n, v)) { applied = false; break; }
        if (applied) {
            for (const st of removals) {
                const p = st.parent;
                if (p && ts.isBlock(p)) {
                    const i = p.statements.indexOf(st);
                    if (i >= 0) p.statements.splice(i, 1);
                }
            }
            removeUnusedConstLiterals(fn);
            fn.__qzcAstRewritten = true;
        }
    }
    return { scalarized };
}

/**
 * 把循环里参数为常量的纯内建调用提到循环前，供 interp 路径复用。
 * 结果对象必须只读；内建全局被遮蔽/改写时整体跳过。
 */
function hoistInvariantBuiltinCalls(fns, fnSf, onlyNames = null) {
    let counter = 0, hoisted = 0;
    const shadowCache = new Map();
    for (let k = 0; k < fns.length; k++) {
        const fn = fns[k];
        if (!fn.body || !fn.name) continue;
        if (onlyNames && !onlyNames.has(fn.name.text)) continue;
        const sf = fnSf.get(fn);
        if (!sf) continue;
        // 整个源文件里任何相关内建全局的遮蔽/改写都放弃：否则用户替换的
        // JSON.parse 等可能每轮有副作用，外提会改变调用次数。
        if (builtinShadowsFor(sf, shadowCache).size) continue;
        const constLits = new Map();
        collectScalarConsts(fn.body, constLits, sf);

        const rewriteBlock = (block) => {
            const out = [];
            for (const st of block.statements) {
                if (isLoop(st)) {
                    const hoists = [];
                    const mapping = new Map();
                    const body = st.statement;
                    if (body && ts.isBlock(body)) {
                        for (const s of body.statements) {
                            if (!ts.isVariableStatement(s) || !(s.declarationList.flags & ts.NodeFlags.Const)) continue;
                            for (const d of s.declarationList.declarations) {
                                if (!ts.isIdentifier(d.name) || !d.initializer || !ts.isCallExpression(d.initializer)) continue;
                                const call = d.initializer;
                                const builtin = pureBuiltinCall(call, constLits, st.getStart(sf), sf);
                                if (!builtin) continue;
                                if (builtin.objectResult && resultEscapesOrMutated(st.statement, d.name.text)) continue;
                                const name = "__qzc_inv_" + (counter++);
                                mapping.set(call.getStart(sf), name);
                                hoists.push(withPos(ts.factory.createVariableStatement(undefined,
                                    ts.factory.createVariableDeclarationList([
                                        withPos(ts.factory.createVariableDeclaration(
                                            withPos(ts.factory.createIdentifier(name), call), undefined, undefined, call), call)
                                    ], ts.NodeFlags.Const)), st));
                                hoisted++;
                            }
                        }
                    }
                    if (hoists.length) {
                        const tr = (ctx) => (node) => {
                            if (ts.isCallExpression(node) && mapping.has(node.getStart(sf))) {
                                return withPos(ts.factory.createIdentifier(mapping.get(node.getStart(sf))), node);
                            }
                            return ts.visitEachChild(node, tr(ctx), ctx);
                        };
                        out.push(...hoists, ts.transform(st, [tr]).transformed[0]);
                    } else {
                        out.push(st);
                    }
                    continue;
                }
                if (ts.isBlock(st)) { out.push(rewriteBlock(st)); continue; }
                out.push(st);
            }
            return withPos(ts.factory.updateBlock(block, out), block);
        };
        const updated = withPos(ts.factory.updateFunctionDeclaration(fn, fn.modifiers, fn.asteriskToken, fn.name,
            fn.typeParameters, fn.parameters, fn.type, rewriteBlock(fn.body)), fn);
        // interpJs 的 stripTsTypes 用 getSourceFile() 取源码文本；合成节点需继承原父链。
        if (fn.parent) updated.parent = fn.parent;
        // getText 仍会返回原函数文本区间；interpJs 用 printer 重建该函数。
        updated.__qzcJsonHoisted = true;
        fns[k] = updated;
        fnSf.set(updated, sf);
    }
    return { hoisted };
}

/* ── finite-domain pure-call memoization ───────────────────────────────
 * A loop body often calls a pure builtin with a small, loop-varying key,
 * e.g. JSON.parse(payloads[i & 3]).  Re-parsing the same small set of
 * payloads on every iteration is pure allocation/parse work.  Instead of
 * special-casing JSON or a property schema, this pass proves:
 *   1. the loop variable is a simple `let i = 0; ...; i++` induction variable;
 *   2. the key is `i & mask` or `i % k`, hence has a finite value set;
 *   3. the array is a loop-invariant const array of string literals;
 *   4. every selected parse is valid at compile time;
 *   5. the parsed result is only read, never mutated, returned, or passed to
 *      an unknown call (resultEscapesOrMutated).
 * It then parses the finite set once before the loop and indexes the cache.
 * The same shape works for any pure one-argument builtin; JSON.parse is the
 * first object-producing case.  Analysis failure keeps the original call. */
function numericValue(n) {
    if (!n) return null;
    if (ts.isNumericLiteral(n)) return Number(n.text);
    if (ts.isPrefixUnaryExpression(n) && n.operator === ts.SyntaxKind.MinusToken
        && ts.isNumericLiteral(n.operand)) return -Number(n.operand.text);
    return null;
}

function simpleLoopVar(loop) {
    if (!ts.isForStatement(loop)) return null;
    const init = loop.initializer;
    if (!init || !ts.isVariableDeclarationList(init) || init.declarations.length !== 1) return null;
    if (!(init.flags & ts.NodeFlags.Let)) return null;
    const d = init.declarations[0];
    if (!ts.isIdentifier(d.name) || numericValue(d.initializer) !== 0) return null;
    const inc = loop.incrementor;
    if (!inc) return null;
    if ((ts.isPostfixUnaryExpression(inc) || ts.isPrefixUnaryExpression(inc))
        && inc.operator === ts.SyntaxKind.PlusPlusToken
        && ts.isIdentifier(inc.operand) && inc.operand.text === d.name.text) return d.name.text;
    if (ts.isBinaryExpression(inc) && inc.operatorToken.kind === ts.SyntaxKind.PlusEqualsToken
        && ts.isIdentifier(inc.left) && inc.left.text === d.name.text
        && numericValue(inc.right) === 1) return d.name.text;
    return null;
}

function finiteIndex(expr, loopVar) {
    if (!expr || !ts.isBinaryExpression(expr) || !ts.isIdentifier(expr.left)
        || expr.left.text !== loopVar) return null;
    const op = expr.operatorToken.kind;
    const v = numericValue(expr.right);
    if (v === null || !Number.isInteger(v) || v < 0 || v > 63) return null;
    let size;
    if (op === ts.SyntaxKind.AmpersandToken) size = v + 1;
    else if (op === ts.SyntaxKind.PercentToken && v > 0) size = v;
    else return null;
    if (size < 1 || size > 64) return null;
    return { size, key: expr };
}

function collectConstArrays(body, out, sf) {
    const walk = (n) => {
        if (!n) return;
        if (ts.isVariableStatement(n) && (n.declarationList.flags & ts.NodeFlags.Const)) {
            for (const d of n.declarationList.declarations) {
                if (ts.isIdentifier(d.name) && d.initializer && ts.isArrayLiteralExpression(d.initializer))
                    out.set(d.name.text, { elements: d.initializer.elements, pos: d.getStart(sf) });
            }
        }
        if (ts.isFunctionDeclaration(n) || ts.isFunctionExpression(n) || ts.isArrowFunction(n)
            || ts.isClassDeclaration(n) || ts.isClassExpression(n)) return;
        ts.forEachChild(n, walk);
    };
    walk(body);
}

function collectCallDecls(loopBody, out) {
    const walk = (n) => {
        if (!n || isLoop(n)) return;   // nested loop has a different induction domain
        if (ts.isVariableStatement(n) && (n.declarationList.flags & ts.NodeFlags.Const)) {
            for (const d of n.declarationList.declarations) {
                if (ts.isIdentifier(d.name) && d.initializer && ts.isCallExpression(d.initializer))
                    out.push({ decl: d, call: d.initializer });
            }
        }
        if (ts.isFunctionDeclaration(n) || ts.isFunctionExpression(n) || ts.isArrowFunction(n)
            || ts.isClassDeclaration(n) || ts.isClassExpression(n)) return;
        ts.forEachChild(n, walk);
    };
    walk(loopBody);
}

function arrayEscapesLoop(body, name) {
    let bad = false;
    const walk = (n) => {
        if (!n || bad) return;
        if (ts.isIdentifier(n) && n.text === name) {
            const p = n.parent;
            if (!(p && ts.isElementAccessExpression(p) && p.expression === n)) bad = true;
            return;
        }
        ts.forEachChild(n, walk);
    };
    walk(body);
    return bad;
}

function finiteJsonParse(call, arrays, loopVar, loopStart, sf, fnMutated, loopBody) {
    const callee = call.expression;
    if (!ts.isPropertyAccessExpression(callee) || !ts.isIdentifier(callee.expression)
        || callee.expression.text !== "JSON" || callee.name.text !== "parse") return null;
    if (call.arguments.length !== 1) return null;
    const arg = call.arguments[0];
    if (!ts.isElementAccessExpression(arg) || !ts.isIdentifier(arg.expression)) return null;
    const arr = arrays.get(arg.expression.text);
    if (!arr || arr.pos >= loopStart || fnMutated.has(arg.expression.text)) return null;
    if (loopBody && arrayEscapesLoop(loopBody, arg.expression.text)) return null;
    const idx = finiteIndex(arg.argumentExpression, loopVar);
    if (!idx || arr.elements.length < idx.size) return null;
    const payloads = [];
    for (let k = 0; k < idx.size; k++) {
        const el = arr.elements[k];
        if (!el || !(ts.isStringLiteral(el) || ts.isNoSubstitutionTemplateLiteral(el))) return null;
        try { JSON.parse(el.text); } catch (_) { return null; }
        payloads.push(el);
    }
    // The argument array must not be mutated in the loop; otherwise the
    // finite-domain proof is stale.
    const mutated = new Set();
    collectMutated(arg, mutated);
    if (mutated.size) return null;
    return { size: idx.size, key: idx.key, arrayName: arg.expression.text, payloads };
}

function makeMemoCache(name, info, sourceCall, anchor) {
    const elems = [];
    for (let k = 0; k < info.size; k++) {
        const arg = withPos(ts.factory.createElementAccessExpression(
            withPos(ts.factory.createIdentifier(info.arrayName), info.payloads[k]),
            withPos(ts.factory.createNumericLiteral(String(k)), info.payloads[k])), info.payloads[k]);
        elems.push(withPos(ts.factory.createCallExpression(sourceCall.expression, undefined, [arg]), sourceCall));
    }
    const init = withPos(ts.factory.createArrayLiteralExpression(elems), sourceCall);
    const decl = ts.factory.createVariableDeclaration(
        ts.factory.createIdentifier(name), undefined, undefined, init);
    return withPos(ts.factory.createVariableStatement(undefined,
        ts.factory.createVariableDeclarationList([decl], ts.NodeFlags.Const)), anchor);
}

function memoizeFiniteDomainCalls(fns, fnSf, onlyNames = null) {
    let counter = 0, memoized = 0;
    const shadowCache = new Map();
    for (let k = 0; k < fns.length; k++) {
        const fn = fns[k];
        if (!fn.body || !fn.name) continue;
        if (onlyNames && !onlyNames.has(fn.name.text)) continue;
        const sf = fnSf.get(fn);
        if (!sf) continue;
        if (builtinShadowsFor(sf, shadowCache).size) continue;
        const arrays = new Map();
        collectConstArrays(fn.body, arrays, sf);
        const fnMutated = new Set();
        collectMutated(fn.body, fnMutated);

        const rewriteBlock = (block) => {
            const out = [];
            for (const st of block.statements) {
                if (isLoop(st)) {
                    const loopVar = simpleLoopVar(st);
                    if (!loopVar) { out.push(st); continue; }
                    const body = st.statement;
                    const decls = [];
                    if (body) collectCallDecls(body, decls);
                    const caches = [];
                    const replacements = new Map();
                    const loopMutated = new Set();
                    collectMutated(body, loopMutated);
                    if (!loopMutated.has(loopVar)) {
                        for (const { decl, call } of decls) {
                            const info = finiteJsonParse(call, arrays, loopVar, st.getStart(sf), sf, fnMutated, body);
                            if (!info) continue;
                            if (resultEscapesOrMutated(st.statement, decl.name.text)) continue;
                            const name = "__qzc_memo_" + (counter++);
                            caches.push(makeMemoCache(name, info, call, st));
                            replacements.set(call.getStart(sf), withPos(
                                ts.factory.createElementAccessExpression(
                                    withPos(ts.factory.createIdentifier(name), call), info.key), call));
                            memoized++;
                        }
                    }
                    if (caches.length) {
                        const tr = (ctx) => (node) => {
                            if (ts.isCallExpression(node) && replacements.has(node.getStart(sf)))
                                return replacements.get(node.getStart(sf));
                            return ts.visitEachChild(node, tr(ctx), ctx);
                        };
                        out.push(...caches, ts.transform(st, [tr]).transformed[0]);
                    } else out.push(st);
                    continue;
                }
                if (ts.isBlock(st)) { out.push(rewriteBlock(st)); continue; }
                out.push(st);
            }
            return withPos(ts.factory.updateBlock(block, out), block);
        };
        if (!arrays.size) continue;
        const updated = withPos(ts.factory.updateFunctionDeclaration(fn, fn.modifiers, fn.asteriskToken, fn.name,
            fn.typeParameters, fn.parameters, fn.type, rewriteBlock(fn.body)), fn);
        if (fn.parent) updated.parent = fn.parent;
        updated.__qzcFiniteMemo = true;
        updated.__qzcAstRewritten = true;   // interpJs must reprint the transformed AST
        fns[k] = updated;
        fnSf.set(updated, sf);
    }
    return { memoized };
}

module.exports = { hoistPureCalls, hoistInvariantBuiltinCalls, memoizeFiniteDomainCalls, foldConstJsonReads, scalarizeLocalObjects, verifyPure };
