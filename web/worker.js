// Runs the C++ simulator away from the page, so that the page never stutters.
import breakfix from "./breakfix.js";

const functions = {
  bugs: ["bf_bugs", "string"],
  planOf: ["bf_plan_of", "string", "number"],
  open: ["bf_open", "number", "string", "number"],
  runTo: ["bf_run_to", null, "number"],
  runAll: ["bf_run_all", null],
  look: ["bf_look", "string", "number"],
  search: ["bf_search", "string", "number", "number", "number"],
  shrink: ["bf_shrink", "string", "number", "number"],
};

const ready = breakfix().then((wasm) =>
  Object.fromEntries(Object.entries(functions).map(([name, [symbol, result, ...types]]) => [name, wasm.cwrap(symbol, result, types)])),
);

onmessage = async ({ data: { id, name, args } }) => {
  const api = await ready;
  const answer = api[name](...args);
  postMessage({ id, answer: functions[name][1] === "string" ? JSON.parse(answer) : answer });
};
