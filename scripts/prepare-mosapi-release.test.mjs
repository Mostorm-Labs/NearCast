import test from 'node:test';
import assert from 'node:assert/strict';
import {mkdtemp, writeFile, rm} from 'node:fs/promises';
import {createHash} from 'node:crypto';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {publicAssets, releaseAssets, verifyAssetHashes, signedReleasePublished, signedBuildRunner, recoveredReleasePublished, archivedSignedJob, resumedLocalPublication} from './prepare-mosapi-release.mjs';

const tag = 'v1.0.12.160';
const names = ['NearCast-1.0.12.160-windows-x64.msi', 'NearCast-v1.0.12.160-script-tools.zip'];
const release = {tag_name:tag, draft:false, published_at:'2026-11-16T16:48:39Z',
  assets:names.flatMap(name => [{name}, {name:name + '.sha256'}])};

test('new release and resume evidence must name one of the two runners in the dedicated group', () => {
  const source = 'a'.repeat(40);
  const repo = {full_name:'Mostorm-Labs/NearCast'};
  const run = {path:'.github/workflows/windows-release.yml', event:'workflow_dispatch', head_sha:source,
    head_branch:'main', repository:repo, head_repository:repo, display_title:'Windows @ ' + source};
  const success = name => ({name, conclusion:'success'});
  const job = {runner_group_name:'windows-build-signing', runner_id:1, runner_name:'windows-ci-01',
    name:'Build and validate Windows x64', steps:[
      success('Test'), success('Sign and verify local Windows packages'), success('Separate the signed local tools from the Launcher scripts'),
      success('Preserve signed packages'), success('Publish local signed GitHub Release')
    ]};
  assert.equal(signedReleasePublished(run, [job], source, source), true);
  assert.equal(archivedSignedJob(run, [job], source), job);
  assert.equal(archivedSignedJob(run, [{...job, runner_name:'another-runner'}], source), undefined);
  assert.equal(archivedSignedJob(run, [{...job, runner_group_name:'Default'}], source), undefined);
  const resumeRun = {...run, display_title:'Resume signed Windows ' + tag};
  const resume = {...job, name:'Resume signed Windows release', steps:[
    success('Restore verified signed packages'), success('Publish local signed GitHub Release')]};
  assert.equal(resumedLocalPublication(resumeRun,[resume],tag,job), true);
  assert.equal(resumedLocalPublication(resumeRun,[{...resume,runner_group_name:'nearcast-windows-signing'}],tag,job), false);
});
test('a release run can validate a source from another branch only after signed publication', () => {
  const source = 'a'.repeat(40), tooling = 'c'.repeat(40);
  const run = {path:'.github/workflows/windows-release.yml', event:'workflow_dispatch',
    head_sha:tooling, display_title:`Windows 1.0.12 · source codex/source @ ${source}`};
  const jobs = [
    {name:'Sign Windows Release / Sign Windows packages', conclusion:'success'},
    {name:'Publish signed GitHub Release', conclusion:'success'},
  ];
  assert.equal(signedReleasePublished(run, jobs, source, tooling), true);
  assert.equal(signedReleasePublished(run, jobs.slice(0, 1), source, tooling), false);
  assert.equal(signedReleasePublished(run, [{...jobs[0], conclusion:'failure'}, jobs[1]], source, tooling), false);
  assert.equal(signedReleasePublished({...run, path:'.github/workflows/windows-build.yml'}, jobs, source, tooling), false);
  assert.equal(signedReleasePublished(run, jobs, 'b'.repeat(40), tooling), false);
});
test('local release requires successful tests, signing and publication on the approved runner', () => {
  const source = 'a'.repeat(40);
  const run = {path:'.github/workflows/windows-release.yml', event:'workflow_dispatch',
    head_sha:source, head_branch:'codex-develop', display_title:'Windows 1.0.12 · source codex-develop @ ' + source};
  const job = {name:'Build and validate Windows x64', runner_group_name:'nearcast-windows-signing',
    status:'in_progress', steps:['Test','Sign and verify local Windows packages','Publish local signed GitHub Release']
      .map(name => ({name, conclusion:'success'}))};
  assert.equal(signedReleasePublished(run, [job], source, source), true);
  assert.equal(signedReleasePublished(run, [{...job, steps:job.steps.slice(0, 2)}], source, source), false);
  assert.equal(signedReleasePublished(run, [{...job, runner_group_name:'Default'}], source, source), false);
  assert.equal(signedReleasePublished({...run, head_branch:'codex/unreviewed'}, [job], source, source), false);
});

test('publication from a signed local build requires both verified runs on the same runner', () => {
  const source = 'a'.repeat(40), tooling = 'c'.repeat(40);
  const metadata = {path:'.github/workflows/windows-release.yml', event:'workflow_dispatch',
    display_title:'Windows v1.0.12.225 @ ' + source,
    repository:{full_name:'Mostorm-Labs/NearCast'}, head_repository:{full_name:'Mostorm-Labs/NearCast'}};
  const buildRun = {...metadata, id:10, head_sha:source, head_branch:'codex-develop',
    status:'completed', conclusion:'failure'};
  const runner = {runner_id:462, runner_group_name:'nearcast-windows-signing'};
  const success = name => ({name, conclusion:'success'});
  const buildJob = {...runner, name:'Build and validate Windows x64', steps:[
    success('Test'), success('Sign and verify local Windows packages'),
    success('Separate the signed local tools from the Launcher scripts'),
    {name:'Publish local signed GitHub Release', conclusion:'failure'},
  ]};
  const publishRun = {...metadata, id:11, head_sha:tooling, head_branch:'codex/rx-release-local-publish'};
  const publishJob = {...runner, name:'Publish a signed local build', steps:[
    success('Verify signed files and build provenance'), success('Publish recovered signed GitHub Release'),
  ]};

  assert.equal(signedBuildRunner(buildRun, [buildJob], source), 462);
  assert.equal(signedBuildRunner({...buildRun, head_branch:'codex/unreviewed'}, [buildJob], source), undefined);
  assert.equal(signedBuildRunner({...buildRun, head_sha:tooling}, [buildJob], source), undefined);
  assert.equal(signedBuildRunner(buildRun, [{...buildJob, steps:buildJob.steps.slice(0, 1)}], source), undefined);
  assert.equal(recoveredReleasePublished(publishRun, [publishJob], source, tooling, 462), true);
  assert.equal(recoveredReleasePublished(publishRun, [publishJob], source, tooling, undefined), false);
  assert.equal(recoveredReleasePublished(publishRun, [{...publishJob, runner_id:463}], source, tooling, 462), false);
  assert.equal(recoveredReleasePublished(publishRun, [{...publishJob, steps:publishJob.steps.slice(0, 1)}], source, tooling, 462), false);
  assert.equal(recoveredReleasePublished({...publishRun, head_sha:source}, [publishJob], source, tooling, 462), false);
});
test('standard resume requires the archived build and the original signing runner', () => {
  const source = 'a'.repeat(40);
  const project = {full_name:'Mostorm-Labs/NearCast'};
  const metadata = {path:'.github/workflows/windows-release.yml', event:'workflow_dispatch',
    head_branch:'codex-develop', repository:project, head_repository:project};
  const build = {...metadata, head_sha:source, display_title:'Windows 1.0.12 @ ' + source};
  const success = name => ({name, conclusion:'success'});
  const runner = {runner_id:462, runner_name:'windows-signing-0', runner_group_name:'nearcast-windows-signing'};
  const original = {...runner, id:123, name:'Build and validate Windows x64', steps:[
    success('Test'), success('Sign and verify local Windows packages'),
    success('Separate the signed local tools from the Launcher scripts'), success('Preserve signed packages'),
  ]};
  const resume = {...metadata, display_title:'Resume signed Windows ' + tag};
  const publisher = {...runner, name:'Resume signed Windows release', steps:[
    success('Restore verified signed packages'), success('Publish local signed GitHub Release'),
  ]};
  assert.equal(archivedSignedJob(build, [original], source), original);
  assert.equal(archivedSignedJob(build, [{...original, steps:original.steps.slice(0,-1)}], source), undefined);
  assert.equal(archivedSignedJob({...build, head_branch:'codex/other'}, [original], source), undefined);
  assert.equal(resumedLocalPublication(resume, [publisher], tag, original), true);
  assert.equal(resumedLocalPublication(resume, [{...publisher, runner_id:463}], tag, original), false);
  assert.equal(resumedLocalPublication(resume, [{...publisher, steps:publisher.steps.slice(0,1)}], tag, original), false);
  assert.equal(resumedLocalPublication({...resume, head_branch:'main'}, [publisher], 'v2.0.0.5', original), false);
});
test('only exact published asset pairs are eligible', () => {
  assert.equal(releaseAssets(tag, release).length, 4);
  const gitHubTools = 'NearCast-Tools-' + tag + '-windows-x64.zip';
  const extraAssets = [...release.assets, {name:gitHubTools}, {name:gitHubTools + '.sha256'}];
  assert.deepEqual(releaseAssets(tag, {...release, assets:extraAssets}), releaseAssets(tag, release));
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
  const attestedDigests = new Map(assets.map(name => [name, '1'.repeat(64)]));
  await assert.rejects(verifyAssetHashes(directory, assets, attestedDigests), /published digest/);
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
