// Runs the WebAssembly build in node: a quiet world, a planted bug, and the fingerprint.
import breakfix from "../web/breakfix.js";
import { writeFileSync } from "node:fs";

const wasm = await breakfix();
const call = (name, result, ...types) => wasm.cwrap(name, result, types);
const open = call("bf_open", "number", "string", "number");
const runTo = call("bf_run_to", null, "number");
const look = call("bf_look", "string", "number");
const search = call("bf_search", "string", "number", "number", "number");
const shrink = call("bf_shrink", "string", "number", "number");
const check = (ok, what) => {
  console.log(`${ok ? "ok    " : "FAILED"}  ${what}`);
  if (!ok) process.exitCode = 1;
};

check(open("7.2.3000000000.60000000000.1500000000.300000000.60000000", 0), "a plan opens");
runTo(20000);
const view = JSON.parse(look(0));
check(view.wrong === "" && view.notes.length > 20 && view.nodes[0].orders > 5, `a quiet world trades: ${view.nodes[0].orders} orders`);

const bug = JSON.parse(call("bf_bugs", "string")()).findIndex(([name]) => name === "sends_before_disk");
let start = performance.now();
const found = JSON.parse(search(1, 2000, bug));
check(found.wrong !== "", `a planted bug is found in storm ${found.seed}: ${found.wrong}`);
const small = JSON.parse(shrink(found.seed, bug));
check(small.after.faults.length <= small.before.faults.length, `and made small: ${small.before.faults.length} faults before, ${small.after.faults.length} after, ${Math.round(performance.now() - start)} ms`);

start = performance.now();
const storms = Number(process.argv[2] ?? 6000);
const print = call("bf_fingerprint", "string", "number")(storms);
console.log(`fingerprint ${print}`);
console.log(`${storms} storms in ${((performance.now() - start) / 1000).toFixed(1)} s`);
if (process.argv[3]) writeFileSync(process.argv[3], `fingerprint ${print}\n`);
