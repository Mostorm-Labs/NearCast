import test from 'node:test';
import assert from 'node:assert/strict';
import {mkdtemp, writeFile, rm} from 'node:fs/promises';
import {createHash} from 'node:crypto';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {publicAssets, releaseAssets, verifyAssetHashes} from './prepare-mosapi-release.mjs';

const tag = 'v1.0.12.160';
const names = ['NearCast-1.0.12.160-windows-x64.msi', 'NearCast-v1.0.12.160-script-tools.zip'];
const release = {tag_name:tag, draft:false, published_at:'2026-11-16T16:48:39Z',
  assets:names.flatMap(name => [{name}, {name:name + '.sha256'}])};
test('only exact published asset pairs are eligible', () => {
  assert.equal(releaseAssets(tag, release).length, 4);
  assert.throws(() => releaseAssets('v1.0.12', release), /exact/);
  assert.throws(() => releaseAssets(tag, {...release, draft:true}), /published/);
  assert.throws(() => releaseAssets(tag, {...release, assets:release.assets.slice(1)}), /MSI/);
  assert.throws(() => releaseAssets(tag, {...release, assets:release.assets.slice(0, -1)}), /Missing/);
  assert.throws(() => releaseAssets(tag, {...release, assets:[...release.assets, release.assets[0]]}), /MSI/);
});
test('hash and checksum filename must both bind the downloaded bytes', async t => {
  const directory = await mkdtemp(join(tmpdir(), 'nearcast-upload-test-'));
  t.after(() => rm(directory, {recursive:true, force:true}));
  for (const name of names) {
    await writeFile(join(directory, name), 'fixture');
    const hash = createHash('sha256').update('fixture').digest('hex');
    await writeFile(join(directory, name + '.sha256'), hash + '  ' + name + '\n');
  }
  const assets = releaseAssets(tag, release);
  await verifyAssetHashes(directory, assets);
  await writeFile(join(directory, names[0]), 'tampered');
  await assert.rejects(verifyAssetHashes(directory, assets), /SHA256 mismatch/);
  await writeFile(join(directory, names[0] + '.sha256'), 'a'.repeat(64) + '  other.msi');
  await assert.rejects(verifyAssetHashes(directory, assets), /filename differs/);
});
test('existing public records must contain one complete exact version and channel', () => {
  const assets = releaseAssets(tag, release);
  const record = {id:9357, attributes:{version:tag, state:'alpha', otaFiles:assets.map(name =>
    ({file:{data:{attributes:{name, url:'https://example.com/' + name}}}}))}};
  assert.equal(publicAssets(tag, {data:[]}, assets), null);
  assert.equal(publicAssets(tag, {data:[record]}, assets).assets.length, 4);
  assert.throws(() => publicAssets(tag, {data:[record, record]}, assets), /Duplicate/);
  assert.throws(() => publicAssets(tag, {data:[record]}, assets, 'release'), /channel/);
  const incomplete = structuredClone(record); incomplete.attributes.otaFiles.pop();
  assert.throws(() => publicAssets(tag, {data:[incomplete]}, assets), /Incomplete/);
  const insecure = structuredClone(record); insecure.attributes.otaFiles[0].file.data.attributes.url='http://example.com/a';
  assert.throws(() => publicAssets(tag, {data:[insecure]}, assets), /insecure/);
});
