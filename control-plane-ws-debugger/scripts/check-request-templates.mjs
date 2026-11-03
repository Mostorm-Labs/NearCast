import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import ts from "typescript";

const root = dirname(fileURLToPath(import.meta.url));
const sourcePath = resolve(root, "../src/main.ts");
const source = readFileSync(sourcePath, "utf8");
const marker = "requestTemplates";
const markerIndex = source.indexOf(marker);

assert.notEqual(markerIndex, -1, "requestTemplates declaration should exist");

const equalsIndex = source.indexOf("=", markerIndex);
const arrayStart = source.indexOf("[", equalsIndex);
const arrayEnd = findMatchingBracket(source, arrayStart);
const arrayLiteral = source.slice(arrayStart, arrayEnd + 1);

const moduleSource = `export const requestTemplates = ${arrayLiteral};`;
const { outputText } = ts.transpileModule(moduleSource, {
  compilerOptions: {
    module: ts.ModuleKind.ES2022,
    target: ts.ScriptTarget.ES2022
  },
  fileName: "request-template-check.ts"
});

const moduleUrl = `data:text/javascript;base64,${Buffer.from(outputText, "utf8").toString("base64")}`;
const { requestTemplates } = await import(moduleUrl);

const template = requestTemplates.find((item) => item.method === "cast.setAudioDelay");

assert.ok(template, "cast.setAudioDelay request template should exist");
assert.equal(template.group, "Audio");
assert.equal(template.title, "Set audio delay");
assert.deepEqual(template.params, { audioDelayMs: 250 });
assert.match(template.description, /audio delay/i);
assert.match(template.caution ?? "", /audio timing|current HID session/i);

const videoStreamTemplate = requestTemplates.find(
  (item) => item.method === "cast.setVideoStreamParams"
);
assert.ok(videoStreamTemplate, "cast.setVideoStreamParams request template should exist");
assert.equal(videoStreamTemplate.group, "Flow");
assert.equal(videoStreamTemplate.title, "Set encoder FPS");
assert.deepEqual(videoStreamTemplate.params, { frameRate: 10 });
assert.match(videoStreamTemplate.description, /encoder frame rate/i);
assert.match(videoStreamTemplate.caution ?? "", /audio\/video streams/i);

const resetVideoStreamTemplate = requestTemplates.find(
  (item) => item.method === "cast.setVideoStreamParams" && item.title === "Reset encoder FPS"
);
assert.ok(resetVideoStreamTemplate, "reset encoder FPS request template should exist");
assert.deepEqual(resetVideoStreamTemplate.params, { resetFields: ["frameRate"] });

for (const method of ["cast.getControlCapabilities", "cast.stopPresentation", "cast.setSessionAudioEnabled", "cast.getControlOperation", "cast.setPresentationSettings", "cast.setPresentationFocus"]) {
  assert.ok(requestTemplates.some((item) => item.method === method), `Missing Unified method: ${method}`);
}
const settings = requestTemplates.filter((item) => item.method === "cast.setPresentationSettings" && item.params.patch);
assert.equal(settings.length, 13);
assert.deepEqual(settings.flatMap((item) => Object.keys(item.params.patch)).sort(),
  ["contentAdaptation","audioControlMode","audioMixMode","capacity","enabledProtocols","profileHint","layoutMode","presentationAutoEnter","presentationMode","presentationSidebar","presentationAudioFollow","presentationFocusOnDoubleClick","presentationGridOnDoubleClick"].sort());
for (const item of settings) { assert.equal(Object.keys(item.params.patch).length, 1); assert.equal(item.params.persist, false); }
assert.doesNotMatch(source, /shouldAutoSendTemplate/, "Selecting any template only prepares the editor");
assert.match(source, /sendEditedButton\.addEventListener\("click"/, "Manual request sending remains explicit");
const canvasGet = requestTemplates.find((item) => item.method === "cast.getPresentationSettings");
assert.ok(canvasGet, "cast.getPresentationSettings request template should exist");
const canvasSet = requestTemplates.find((item) => item.method === "cast.setPresentationSettings" && item.params.canvasMode === "adaptive");
assert.ok(canvasSet, "presentation canvas request template should exist");
assert.equal(canvasSet.params.baseWidth, 1280);
assert.equal(canvasSet.params.baseHeight, 720);
assert.equal(canvasSet.params.maxWidth, 1920);
assert.equal(canvasSet.params.maxHeight, 1080);

function findMatchingBracket(text, start) {
  assert.equal(text[start], "[", "requestTemplates should be initialized with an array literal");

  let depth = 0;
  let inString = false;
  let quote = "";
  let escaping = false;

  for (let index = start; index < text.length; index += 1) {
    const char = text[index];

    if (inString) {
      if (escaping) {
        escaping = false;
      } else if (char === "\\") {
        escaping = true;
      } else if (char === quote) {
        inString = false;
      }
      continue;
    }

    if (char === '"' || char === "'" || char === "`") {
      inString = true;
      quote = char;
      continue;
    }

    if (char === "[") {
      depth += 1;
    } else if (char === "]") {
      depth -= 1;
      if (depth === 0) {
        return index;
      }
    }
  }

  throw new Error("requestTemplates array literal is not closed");
}
