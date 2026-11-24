import test from 'node:test';
import assert from 'node:assert/strict';
import {selectReleaseTarget, runnerSelector, resumeTarget, hasArchiveNotice} from './select-windows-release-runner.mjs';

const sha = 'a'.repeat(40);
const commit = 'b'.repeat(40);
const release = {ref: 'refs/heads/main', sha, defaultTarget: '', inputs: {self_hosted: true, publish: true}};
const withInputs = (base, inputs) => ({...base, inputs: {...base.inputs, ...inputs}});

test('both release branches use the new group by default and keep explicit targets', () => {
  assert.equal(selectReleaseTarget(release), 'windows-ci');
  assert.equal(selectReleaseTarget({...release, ref: 'refs/heads/codex-develop'}), 'windows-ci');
  assert.equal(selectReleaseTarget({...release, defaultTarget: 'legacy'}), 'legacy');
  assert.deepEqual(runnerSelector('legacy'), {group: 'nearcast-windows-signing', labels: ['self-hosted','Windows','X64']});
  assert.deepEqual(runnerSelector('windows-ci'), {group: 'windows-build-signing', labels: ['self-hosted','Windows','X64','build']});
  for (const label of ['windows-ci-01', 'windows-ci-02']) {
    assert.equal(selectReleaseTarget(withInputs(release, {runner_target: label})), label);
    assert.deepEqual(runnerSelector(label).labels, ['self-hosted','Windows','X64','build',label]);
  }
});

test('only a trusted branch head is eligible and old hosted, side-branch and diagnostics paths still work', () => {
  const dev = {...release, defaultTarget: 'windows-ci', ref: 'refs/heads/codex-develop'};
  assert.equal(selectReleaseTarget(dev), 'windows-ci');
  assert.equal(selectReleaseTarget(withInputs(dev, {source_branch:'codex-develop', source_commit:sha})), 'windows-ci');
  assert.equal(selectReleaseTarget(withInputs(dev, {source_branch:'codex/release', source_commit:commit})), 'legacy');
  assert.equal(selectReleaseTarget(withInputs(dev, {self_hosted:false})), 'legacy');
  assert.equal(selectReleaseTarget(withInputs(dev, {native_touch_diagnostics:true})), 'legacy');
  assert.throws(() => selectReleaseTarget(withInputs(dev, {runner_target:'windows-ci-01', source_commit:commit})), /branch head/);
  assert.throws(() => selectReleaseTarget(withInputs(release, {runner_target:'anything'})), /runner target/);
});

test('artifact-only dispatch cannot reach a legacy, upload, diagnostic or resume path', () => {
  assert.equal(selectReleaseTarget(withInputs(release, {publish:false})), 'windows-ci');
  const signed = withInputs(release, {publish:false, runner_target:'windows-ci'});
  assert.equal(selectReleaseTarget(signed), 'windows-ci');
  for (const input of [
    {runner_target:'legacy'}, {existing_tag:'v1.0.12.11'}, {resume_signed_tag:'v1.0.12.11'},
    {native_touch_diagnostics:true}, {self_hosted:false}
  ]) assert.throws(() => selectReleaseTarget(withInputs(signed,input)), /artifact-only/);
  assert.throws(() => selectReleaseTarget(withInputs(release, {runner_target:'windows-ci', resume_signed_tag:'v1.0.12.11'})), /run ID/);
});

test('resuming pins the new job to the original runner and recognizes a legacy archive', () => {
  const project = {full_name:'Mostorm-Labs/NearCast'};
  const run = {id:23, event:'workflow_dispatch', path:'.github/workflows/windows-release.yml', status:'completed',
    head_sha:sha, head_branch:'main', repository:project, head_repository:project, display_title:'Windows @ ' + sha};
  const job = {name:'Build and validate Windows x64', runner_group_name:'windows-build-signing', runner_name:'windows-ci-02', runner_id:21,
    steps:['Test','Sign and verify local Windows packages','Separate the signed local tools from the Launcher scripts','Preserve signed packages']
      .map(name => ({name,conclusion:'success'}))};
  assert.equal(resumeTarget('windows-ci','main',run,[job]),'windows-ci-02');
  assert.equal(resumeTarget('windows-ci','main',run,[{...job,runner_group_name:'nearcast-windows-signing',runner_name:'windows-signing-0'}]),'legacy');
  assert.throws(() => resumeTarget('windows-ci-01','main',run,[job]),/original runner/);
  assert.throws(() => resumeTarget('windows-ci','codex-develop',run,[job]),/original run/);
  assert.throws(() => resumeTarget('windows-ci','main',run,[{...job,runner_name:'unapproved'}]),/signed archive/);
});

test('the run receipt binds the exact release tag', () => {
  const entry = {annotation_level:'notice',title:'NearCast signed package manifest',message:'v1.0.12.11 ' + sha.padEnd(64, 'c')};
  assert.equal(hasArchiveNotice([entry],'v1.0.12.11'),true);
  assert.equal(hasArchiveNotice([entry],'v1.0.12.1'),false);
  assert.equal(hasArchiveNotice([{...entry,message:'v1.0.12.11 invalid'}],'v1.0.12.11'),false);
});
