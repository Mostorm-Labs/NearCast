import {appendFile} from 'node:fs/promises';
import {pathToFileURL} from 'node:url';
import {archivedSignedJob, githubJson} from './prepare-mosapi-release.mjs';

const newRunners = ['windows-ci-01', 'windows-ci-02'];
const targets = ['legacy', 'windows-ci', ...newRunners];
const releaseTag = /^v\d+\.\d+\.\d+\.\d+$/;

export function selectReleaseTarget({inputs, defaultTarget, ref, sha}) {
  const selected = inputs.runner_target || 'default';
  const automatic = selected === 'default';
  const target = automatic ? defaultTarget || 'windows-ci' : selected;
  if (!targets.includes(target)) throw Error('Unknown Windows release runner target');

  const developmentHead = ref === 'refs/heads/codex-develop' &&
    (!inputs.source_branch || inputs.source_branch === 'codex-develop') &&
    (!inputs.source_commit || inputs.source_commit === sha);
  const mainHead = ref === 'refs/heads/main' && !inputs.development && !inputs.source_branch && !inputs.source_commit;
  const eligible = inputs.self_hosted && !inputs.native_touch_diagnostics && !inputs.receiver_test_fixture_commit &&
    (mainHead || developmentHead);
  const resume = inputs.resume_signed_tag || '';
  const runId = inputs.resume_run_id || '';
  if (inputs.publish === false && (!eligible || target === 'legacy' || resume || inputs.existing_tag)) {
    throw Error('An artifact-only release requires a new runner and a normal release build');
  }
  if (!eligible && !automatic && target !== 'legacy') {
    throw Error('The new runners require a self-hosted release from an approved branch head');
  }
  if ((resume && !releaseTag.test(resume)) || (runId && (!resume || !/^[1-9]\d{0,19}$/.test(runId)))) {
    throw Error('Resume requires an exact release tag and a valid original run ID when supplied');
  }
  const resolved = eligible ? target : 'legacy';
  if (resume && resolved !== 'legacy' && !runId) throw Error('The original run ID is required to resume on the new runners');
  return resolved;
}

export function runnerSelector(target) {
  const baseLabels = ['self-hosted', 'Windows', 'X64'];
  if (target === 'legacy') return {group: 'nearcast-windows-signing', labels: baseLabels};
  if (!targets.includes(target)) throw Error('Unknown Windows release runner target');
  const labels = [...baseLabels, 'build'];
  if (newRunners.includes(target)) labels.push(target);
  return {group: 'windows-build-signing', labels};
}

export function resumeTarget(requested, branch, run, jobs) {
  if (run.status !== 'completed' || run.head_branch !== branch) {
    throw Error('The original run must be completed and belong to this release branch');
  }
  const job = archivedSignedJob(run, jobs, run.head_sha);
  if (!job) throw Error('The original run did not preserve a signed archive on an approved runner');
  const original = job.runner_group_name === 'windows-build-signing' ? job.runner_name : 'legacy';
  if (requested !== 'windows-ci' && requested !== original) {
    throw Error('A signed release must resume on its original runner');
  }
  return original;
}

export function hasArchiveNotice(annotations, tag) {
  return annotations.some(annotation => {
    const [noticeTag, seal, extra] = annotation.message.trim().split(' ');
    return annotation.annotation_level === 'notice' && annotation.title === 'NearCast signed package manifest' &&
      noticeTag === tag && /^[a-f0-9]{64}$/.test(seal) && extra === undefined;
  });
}

async function main() {
  const inputs = JSON.parse(process.env.RELEASE_INPUTS);
  const target = selectReleaseTarget({
    inputs, defaultTarget: process.env.DEFAULT_RUNNER_TARGET, ref: process.env.GITHUB_REF, sha: process.env.GITHUB_SHA
  });
  let resume = target;
  if (inputs.resume_run_id) {
    const path = 'actions/runs/' + inputs.resume_run_id;
    const [run, {jobs}] = await Promise.all([githubJson(path), githubJson(path + '/jobs?per_page=100')]);
    resume = resumeTarget(target, process.env.GITHUB_REF_NAME, run, jobs);
    const origin = archivedSignedJob(run, jobs, run.head_sha);
    for (let page = 1; ; page++) {
      const annotations = await githubJson('check-runs/' + origin.id + '/annotations?per_page=100&page=' + page);
      if (hasArchiveNotice(annotations, inputs.resume_signed_tag)) break;
      if (annotations.length < 100) throw Error('The original run does not contain the requested archive receipt');
    }
  }
  const outputs = {
    selector: JSON.stringify(runnerSelector(target)),
    'new-host': String(target !== 'legacy'),
    'resume-selector': JSON.stringify(runnerSelector(resume)),
    'resume-new-host': String(resume !== 'legacy')
  };
  await appendFile(process.env.GITHUB_OUTPUT, Object.entries(outputs).map(([key,value]) => key + '=' + value + '\n').join(''));
}

if (process.argv[1] && pathToFileURL(process.argv[1]).href === import.meta.url) await main();
