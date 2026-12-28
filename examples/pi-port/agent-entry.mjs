// pi agent-core entry for qzjs (template: run.mjs substitutes __PI_ROOT__/__REPO__).
// Runs one real agent turn against pi's faux provider: no network, but the
// whole agent loop (turn/message events, context building, tool plumbing).
import "__REPO__/examples/pi-port/intl-shim.js";
import "__REPO__/examples/pi-port/web-shim.js";
import "__REPO__/examples/node-compat/index.ts";
import { registerFauxProvider, fauxAssistantMessage } from "__PI_ROOT__/@mariozechner/pi-ai/dist/index.js";
import { Agent } from "__PI_ROOT__/@mariozechner/pi-agent-core/dist/index.js";

(async function () {
    const faux = registerFauxProvider({ models: [{ id: "faux-model", name: "Faux Model" }] });
    faux.setResponses([fauxAssistantMessage("hello from pi")]);

    const agent = new Agent({
        initialState: { model: faux.getModel(), systemPrompt: "test", tools: [] },
        getApiKey: function () { return "fake"; },
    });
    const events = [];
    agent.subscribe(function (ev) { events.push(ev.type); });

    await agent.prompt("hi");
    console.log("EVENTS " + events.join(","));
    console.log("MESSAGES " + agent.state.messages.length);
    const last = agent.state.messages[agent.state.messages.length - 1];
    console.log("LAST " + JSON.stringify(last.content));
})().catch(function (e) {
    console.error("AGENT-FAIL " + (e && e.name) + ": " + (e && e.message));
    console.error(e && e.stack);
});
