import { execFileSync } from 'node:child_process';
import { appendFileSync } from 'node:fs';
import { resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const repository = 'Mostorm-Labs/NearCast';
const workflow = '.github/workflows/windows-release.yml';
const sourceBranch = 'codex-develop';

export function selectUnsignedArtifact({ runId, source, version }, { run, jobs, artifacts, branchSha }) {
  if (!/^[1-9]\d*$/.test(runId) || !/^[0-9a-f]{40}$/.test(source) ||
      !/^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)$/.test(version)) {
    throw Error('Recovery requires the original run ID, exact source SHA and logical version');
  }
  if (String(run.id) !== runId || run.event !== 'workflow_dispatch' ||
      run.path?.split('@')[0] !== workflow || run.status !== 'completed' ||
      run.head_branch !== sourceBranch || run.head_sha !== source || branchSha !== source) {
    throw Error('Recovery requires a completed Windows Release run of the exact current codex-develop tip');
  }
  const validated = jobs.some(job => job.name === 'Build and validate Windows x64' &&
    job.conclusion === 'success' && ['Test', 'Transfer validated packages to the signer'].every(name =>
      job.steps?.some(step => step.name === name && step.conclusion === 'success')));
  if (!validated) throw Error('Recovery requires a passed Windows build, tests and artifact transfer');
  if (jobs.some(job => job.conclusion === 'success' &&
      (job.name.endsWith(' / Sign Windows packages') || job.name === 'Publish signed GitHub Release'))) {
    throw Error('The original release is already signed or published. Resume the publish job instead.');
  }

  const prefix = 'nearcast-unsigned-v' + version + '.';
  const candidates = artifacts.filter(artifact =>
    artifact.name.startsWith(prefix) &&
    /^[1-9]\d{0,4}$/.test(artifact.name.slice(prefix.length)) &&
    Number(artifact.name.slice(prefix.length)) <= 65535);
  const [artifact] = candidates;
  if (candidates.length !== 1 || artifact.expired !== false ||
      !/^[1-9]\d*$/.test(String(artifact.id)) || !/^sha256:[0-9a-f]{64}$/.test(artifact.digest) ||
      !Number.isSafeInteger(artifact.size_in_bytes) || artifact.size_in_bytes <= 0) {
    throw Error('Expected one unexpired unsigned artifact with a GitHub SHA-256 digest');
  }
  return { id: String(artifact.id), tag: artifact.name.slice('nearcast-unsigned-'.length) };
}

function main() {
  const [runId, source, version] = process.argv.slice(2);
  if (!/^[1-9]\d*$/.test(runId)) throw Error('Invalid Windows Release run ID');
  const api = route => JSON.parse(execFileSync('gh', ['api', 'repos/' + repository + '/' + route],
    { encoding: 'utf8', maxBuffer: 8 * 1024 * 1024 }));
  const runPath = 'actions/runs/' + runId;
  const { id, tag } = selectUnsignedArtifact({ runId, source, version }, {
    run: api(runPath),
    jobs: api(runPath + '/jobs?filter=all&per_page=100').jobs,
    artifacts: api(runPath + '/artifacts?per_page=100').artifacts,
    branchSha: api('git/ref/heads/' + sourceBranch).object.sha
  });
  if (api('git/matching-refs/tags/' + tag).some(ref => ref.ref === 'refs/tags/' + tag)) {
    throw Error('The release tag already exists. Resume its original publication instead.');
  }
  if (process.env.GITHUB_OUTPUT) {
    appendFileSync(process.env.GITHUB_OUTPUT, 'artifact_id=' + id + '\ntag=' + tag + '\n');
  }
  console.log('Verified original release ' + tag + ' with unsigned artifact ' + id + ' from run ' + runId);
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) main();
