import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const root = dirname(fileURLToPath(import.meta.url));
const source = readFileSync(resolve(root, "../src/main.ts"), "utf8");
const styles = readFileSync(resolve(root, "../src/styles.css"), "utf8");

assert.doesNotMatch(source, /id="sidMetric"/, "Telemetry metrics should not render a SID metric tile");
assert.doesNotMatch(source, /\bconst\s+sidMetric\b/, "SID metric element lookup should be removed");

const metricsRule = cssRule(styles, ".metrics");
assert.match(
  metricsRule,
  /grid-template-columns:\s*repeat\(3,\s*minmax\(0,\s*1fr\)\)/,
  "Telemetry metrics should use three balanced columns"
);

const filterRowRule = cssRule(styles, ".filter-row");
assert.match(filterRowRule, /align-items:\s*center/, "Filter buttons should be vertically centered");
assert.match(filterRowRule, /padding:\s*10px 14px/, "Filter row should have balanced vertical padding");

function cssRule(css, selector) {
  const escapedSelector = selector.replaceAll(".", "\\.");
  const match = css.match(new RegExp(`${escapedSelector}\\s*\\{(?<body>[^}]*)\\}`));
  assert.ok(match?.groups?.body, `${selector} rule should exist`);
  return match.groups.body;
}
