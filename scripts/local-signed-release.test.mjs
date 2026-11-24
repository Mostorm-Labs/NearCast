import test from 'node:test';
import assert from 'node:assert/strict';
import {mkdtemp, mkdir, readFile, writeFile, rm} from 'node:fs/promises';
import {createHash} from 'node:crypto';
import {execFileSync, spawnSync} from 'node:child_process';
import {tmpdir} from 'node:os';
import {delimiter, join} from 'node:path';
import {fileURLToPath} from 'node:url';
import {archiveSignedRelease, readSignedRelease, restoreSignedRelease, signedPackageNames} from './local-signed-release.mjs';

test('signed archives preserve exact packages and reject replacement or tampering', async t => {
  const root = await mkdtemp(join(tmpdir(), 'nearcast-signed-archive-test-'));
  t.after(() => rm(root, {recursive:true, force:true}));
  const buildDir = join(root, 'checkout');
  const archiveRoot = join(root, 'signed-releases');
  const restored = join(root, 'new-checkout', 'dist');
  await mkdir(buildDir);
  const identity = {tag:'v1.0.12.225', branch:'codex-develop', source:'a'.repeat(40), runId:'123', runner:'windows-signing-0'};
  const names = signedPackageNames(identity.tag);
  for (const name of names) {
    const contents = 'test-only package contents: ' + name;
    await writeFile(join(buildDir, name), contents);
    await writeFile(join(buildDir, name + '.sha256'), createHash('sha256').update(contents).digest('hex') + '  ' + name + '\n');
  }
  await writeFile(join(buildDir, 'release-notes.md'), 'fixture');
  const seal = await archiveSignedRelease(archiveRoot, buildDir, identity);
  const archive = await readSignedRelease(archiveRoot, identity.tag);
  assert.equal(archive.seal, seal);
  assert.equal(archive.manifest.source, identity.source);
  await restoreSignedRelease(archive, restored);
  assert.equal(await readFile(join(restored, names[0]), 'utf8'), 'test-only package contents: ' + names[0]);
  await assert.rejects(archiveSignedRelease(archiveRoot, buildDir, {...identity, runId:'456'}));
  await assert.rejects(readSignedRelease(archiveRoot, '../checkout'));
  await writeFile(join(archive.directory, names[0]), 'tampered after signing');
  await assert.rejects(restoreSignedRelease(archive, join(root, 'tampered', 'dist')), /digest/i);
});

test('retrying a partial draft preserves its tag and skips already verified uploads', async t => {
  const root = await mkdtemp(join(tmpdir(), 'nearcast-publisher-test-'));
  t.after(() => rm(root, {recursive:true, force:true}));
  const work = join(root, 'work');
  const remote = join(root, 'remote.git');
  const bin = join(root, 'bin');
  const dist = join(work, 'dist');
  const statePath = join(root, 'github.json');
  const stubPath = join(root, 'gh-stub.mjs');
  await mkdir(dist, {recursive:true});
  await mkdir(bin);
  const bash = process.env.NEARCAST_RELEASE_TEST_BASH ?? 'bash';
  const git = (...args) => execFileSync('git', args, {cwd:work, encoding:'utf8', stdio:['ignore','pipe','pipe']}).trim();
  git('init', '--bare', remote);
  git('init', '-b', 'codex-develop');
  git('config', 'user.name', 'Test');
  git('config', 'user.email', 'test@example.invalid');
  git('commit', '--allow-empty', '-m', 'validated source');
  git('remote', 'add', 'origin', remote);
  git('push', 'origin', 'codex-develop');
  const commit = git('rev-parse', 'HEAD');
  const tag = 'v1.0.12.225';
  for (const name of signedPackageNames(tag)) {
    await writeFile(join(dist, name), name);
    const hash = createHash('sha256').update(name).digest('hex');
    await writeFile(join(dist, name + '.sha256'), hash + '  ' + name + '\n');
  }
  await writeFile(join(dist, 'release-notes.md'), 'fixture');
  await writeFile(statePath, JSON.stringify({draft:null, uploads:[], assets:{}}));
  await writeFile(join(bin, 'gh'), '#!/usr/bin/env bash\nexec node "$NEARCAST_RELEASE_GH_STUB" "$@"\n', {mode:0o755});
  await writeFile(stubPath, `
import {readFileSync, writeFileSync} from 'node:fs';
import {createHash} from 'node:crypto';
import {basename} from 'node:path';
const path = process.env.NEARCAST_RELEASE_GH_STATE;
const state = JSON.parse(readFileSync(path));
const [group, command, ...args] = process.argv.slice(2);
const save = () => writeFileSync(path, JSON.stringify(state));
if (group === 'api') {
  for (const [name, digest] of Object.entries(state.assets)) console.log([name, 'uploaded', digest].join('\\t'));
} else if (group === 'release' && command === 'view') {
  if (state.draft === null) { console.error('release not found'); process.exit(1); }
  const field = args[args.indexOf('--json') + 1];
  console.log({isDraft:state.draft, databaseId:42, url:'https://example.invalid/release'}[field]);
} else if (group === 'release' && command === 'create') {
  state.draft = true;
  save();
} else if (group === 'release' && command === 'upload') {
  const files = args.slice(1, -1);
  state.uploads.push(files.map(file => basename(file)));
  for (const file of state.uploads.length === 1 ? files.slice(0, 1) : files) {
    state.assets[basename(file)] = 'sha256:' + createHash('sha256').update(readFileSync(file)).digest('hex');
  }
  save();
  if (state.uploads.length === 1) process.exit(1);
} else if (group === 'release' && command === 'edit') {
  state.draft = false;
  save();
} else {
  console.error('unexpected mock GitHub command', group, command);
  process.exit(1);
}
`);
  const publisher = fileURLToPath(new URL('./publish-windows-release.sh', import.meta.url));
  const env = {
    ...process.env, PATH:bin + delimiter + process.env.PATH,
    NEARCAST_RELEASE_GH_STATE:statePath, NEARCAST_RELEASE_GH_STUB:stubPath,
    RELEASE_TAG:tag, SOURCE_BRANCH:'codex-develop', SOURCE_COMMIT:commit, LOCAL_SIGNED_BUILD_RUN_ID:'100',
    GITHUB_RUN_ID:'100', GITHUB_SHA:commit, GITHUB_REPOSITORY:'Mostorm-Labs/NearCast', MAKE_LATEST:'false', PRERELEASE:'true',
  };
  const invoke = overrides => spawnSync(bash, [publisher], {cwd:work, env:{...env, ...overrides}, encoding:'utf8'});
  const first = invoke({});
  assert.equal(first.status, 1, first.stderr || first.error?.message);
  const draft = JSON.parse(await readFile(statePath));
  assert.equal(draft.draft, true);
  assert.equal(Object.keys(draft.assets).length, 1, first.stderr);
  const originalTag = git('rev-parse', tag);
  git('commit', '--allow-empty', '-m', 'advance development while uploading');
  git('push', 'origin', 'codex-develop');
  const resumed = invoke({GITHUB_RUN_ID:'101', GITHUB_SHA:git('rev-parse', 'HEAD')});
  assert.equal(resumed.status, 0, resumed.stderr || resumed.error?.message);
  const published = JSON.parse(await readFile(statePath));
  assert.equal(published.draft, false);
  assert.equal(published.uploads[1].length, 9);
  assert.ok(!published.uploads[1].includes(Object.keys(draft.assets)[0]));
  assert.equal(git('rev-parse', tag), originalTag);
  assert.equal(git('rev-parse', tag + '^{commit}'), commit);
  assert.equal(invoke({GITHUB_RUN_ID:'102'}).status, 0);
  assert.equal(JSON.parse(await readFile(statePath)).uploads.length, 2);
});
