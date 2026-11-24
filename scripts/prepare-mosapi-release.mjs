import {execFileSync} from 'node:child_process';
import {createHash} from 'node:crypto';
import {appendFile, mkdir, mkdtemp, readFile, rename, rm, writeFile} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {basename, dirname, join, resolve} from 'node:path';
import {fileURLToPath} from 'node:url';
import {setTimeout as sleep} from 'node:timers/promises';

const repository = 'Mostorm-Labs/NearCast';
const updatesUrl = 'https://mosapi.auditoryworks.co/v1/updates/product/nearcast-rx-windows?limit=1000';
export function publicAssets(tag, updates, names, channel = 'alpha') {
  if (!Array.isArray(updates.data)) throw Error('Unknown public Mosapi update response');
  const matches = updates.data.filter(item => String((item.attributes ?? item).version).replace(/^v/, '') === tag.slice(1));
  if (!matches.length) return null;
  if (matches.length !== 1) throw Error('Duplicate Mosapi version records');
  const update = matches[0], value = update.attributes ?? update;
  if (value.state !== channel) throw Error('Existing update channel differs');
  const files = (value.otaFiles?.data ?? value.otaFiles ?? []).map(item => {
    const ota = item.attributes ?? item;
    return ota.file?.data?.attributes ?? ota.file?.data ?? ota.file?.attributes ?? ota.file;
  });
  if (files.length !== names.length) throw Error('Incomplete or unexpected Mosapi asset set');
  const assets = names.map(name => {
    const found = files.filter(file => file?.name === name);
    if (found.length !== 1 || new URL(found[0].url).protocol !== 'https:') throw Error('Missing, duplicate or insecure Mosapi asset: ' + name);
    return {name, url:found[0].url};
  });
  return {id:update.id, assets};
}

async function verifyPublicAssets(tag, directory, names, updates) {
  const record = publicAssets(tag, updates, names, process.env.MOSAPI_CHANNEL || 'alpha');
  if (!record) throw Error('Mosapi update is not publicly visible');
  for (const asset of record.assets) {
    const local = await readFile(join(directory, asset.name));
    const expected = createHash('sha256').update(local).digest('hex');
    const response = await fetch(asset.url, {signal:AbortSignal.timeout(120000)});
    if (!response.ok || !response.body) throw Error('Asset download failed: ' + asset.name);
    const hash = createHash('sha256'); let size = 0;
    for await (const chunk of response.body) {
      size += chunk.length;
      if (size > local.length) throw Error('Public asset length differs: ' + asset.name);
      hash.update(chunk);
    }
    if (size !== local.length || hash.digest('hex') !== expected) throw Error('Public asset SHA256 differs: ' + asset.name);
  }
  console.log(`Mosapi update ${record.id}: ${names.length} public assets match GitHub bytes`);
  return record.id;
}

async function queryUpdates() {
  const response = await fetch(updatesUrl, {signal:AbortSignal.timeout(30000)});
  if (!response.ok) throw Error('Cannot check existing Mosapi updates: ' + response.status);
  return response.json();
}
export function releaseAssets(tag, release) {
  if (!/^v\d+\.\d+\.\d+\.\d+$/.test(tag)) throw Error('Expected exact vX.Y.Z.Build tag');
  if (release.tag_name !== tag || release.draft || !release.published_at) throw Error('Release must be published and match tag');
  const msi = (release.assets ?? []).filter(a => a.name === `NearCast-${tag.slice(1)}-windows-x64.msi`);
  const names = [msi[0]?.name, `NearCast-${tag}-script-tools.zip`];
  if (msi.length !== 1) throw Error('Release needs one exact MSI asset');
  for (const name of names) for (const suffix of ['', '.sha256']) {
    if (release.assets.filter(a => a.name === name + suffix).length !== 1) throw Error('Missing or ambiguous asset: ' + name + suffix);
  }
  return names.flatMap(name => [name, name + '.sha256']);
}

export async function verifyAssetHashes(directory, names, publishedDigests) {
  for (const name of names.filter(name => !name.endsWith('.sha256'))) {
    if (basename(name) !== name || /[\\/]/.test(name)) throw Error('Invalid asset name');
    const checksum = await readFile(join(directory, name + '.sha256'));
    const match = checksum.toString('utf8').trim().match(/^([a-f0-9]{64})\s+\*?(.+)$/i);
    if (!match || match[2] !== name) throw Error('Checksum filename differs: ' + name);
    const actual = createHash('sha256').update(await readFile(join(directory, name))).digest('hex');
    if (actual !== match[1].toLowerCase()) throw Error('SHA256 mismatch: ' + name);
    if (publishedDigests && (actual !== publishedDigests.get(name) ||
        createHash('sha256').update(checksum).digest('hex') !== publishedDigests.get(name + '.sha256'))) {
      throw Error('Asset differs from its published digest: ' + name);
    }
  }
}

function tagAssetDigests(message, assets) {
  if (!message.includes('\nAsset SHA256:')) return undefined; // Releases created before tag digests.
  const entries = [...message.matchAll(/^Asset SHA256: ([a-f0-9]{64})  (\S+)$/gm)];
  const digests = new Map(entries.map(([, hash, name]) => [name, hash]));
  if (entries.length !== assets.length || digests.size !== assets.length ||
      assets.some(asset => !digests.has(asset.name) || asset.digest !== `sha256:${digests.get(asset.name)}`)) {
    throw Error('GitHub assets differ from the signed release tag digests');
  }
  return digests;
}

function approvedSigningRunner(job) {
  return job.runner_group_name === 'nearcast-windows-signing' ||
    (job.runner_group_name === 'windows-build-signing' &&
      ['windows-ci-01', 'windows-ci-02'].includes(job.runner_name));
}

function localReleasePublished(run, jobs, sourceCommit, toolingCommit) {
  return sourceCommit === toolingCommit &&
    ['main', 'codex-develop'].includes(run.head_branch) &&
    jobs.some(job => job.name === 'Build and validate Windows x64' &&
      approvedSigningRunner(job) &&
      ['Test', 'Sign and verify local Windows packages', 'Publish local signed GitHub Release']
        .every(name => job.steps?.some(step => step.name === name && step.conclusion === 'success')));
}

function releaseWorkflowMatches(run, sourceCommit, toolingCommit) {
  return run.event === 'workflow_dispatch' &&
    run.path?.split('@')[0] === '.github/workflows/windows-release.yml' &&
    run.head_sha === toolingCommit && run.display_title?.endsWith(` @ ${sourceCommit}`);
}

function ownReleaseRun(run) {
  return run.repository?.full_name === repository && run.head_repository?.full_name === repository;
}

function succeededSteps(job, names) {
  return names.every(name => job.steps?.some(step => step.name === name && step.conclusion === 'success'));
}

export function signedBuildRunner(run, jobs, sourceCommit) {
  if (!ownReleaseRun(run) || !releaseWorkflowMatches(run, sourceCommit, sourceCommit) ||
      !['main', 'codex-develop'].includes(run.head_branch) ||
      run.status !== 'completed' || run.conclusion !== 'failure') return undefined;
  return jobs.find(job => job.name === 'Build and validate Windows x64' &&
    approvedSigningRunner(job) && job.runner_id > 0 &&
    succeededSteps(job, ['Test', 'Sign and verify local Windows packages',
      'Separate the signed local tools from the Launcher scripts']) &&
    job.steps.some(step => step.name === 'Publish local signed GitHub Release' && step.conclusion === 'failure'))?.runner_id;
}

export function recoveredReleasePublished(run, jobs, sourceCommit, toolingCommit, runnerId) {
  return Number.isInteger(runnerId) && runnerId > 0 && ownReleaseRun(run) &&
    releaseWorkflowMatches(run, sourceCommit, toolingCommit) &&
    jobs.some(job => job.name === 'Publish a signed local build' &&
      job.runner_id === runnerId && approvedSigningRunner(job) &&
      succeededSteps(job, ['Verify signed files and build provenance', 'Publish recovered signed GitHub Release']));
}

export function archivedSignedJob(run, jobs, sourceCommit) {
  if (!ownReleaseRun(run) || !releaseWorkflowMatches(run, sourceCommit, sourceCommit) ||
      !['main', 'codex-develop'].includes(run.head_branch)) return undefined;
  return jobs.find(job => job.name === 'Build and validate Windows x64' &&
    approvedSigningRunner(job) && job.runner_id > 0 &&
    succeededSteps(job, ['Test', 'Sign and verify local Windows packages',
      'Separate the signed local tools from the Launcher scripts', 'Preserve signed packages']));
}

export function resumedLocalPublication(run, jobs, tag, buildJob) {
  return ownReleaseRun(run) && run.event === 'workflow_dispatch' &&
    run.path?.split('@')[0] === '.github/workflows/windows-release.yml' &&
    run.display_title === 'Resume signed Windows ' + tag &&
    jobs.some(job => job.name === 'Resume signed Windows release' &&
      approvedSigningRunner(job) && job.runner_group_name === buildJob.runner_group_name &&
      job.runner_name === buildJob.runner_name && job.runner_id === buildJob.runner_id &&
      succeededSteps(job, ['Restore verified signed packages', 'Publish local signed GitHub Release']));
}

export function signedReleasePublished(run, jobs, sourceCommit, toolingCommit) {
  return releaseWorkflowMatches(run, sourceCommit, toolingCommit) &&
    (localReleasePublished(run, jobs, sourceCommit, toolingCommit) ||
      (jobs.some(job => job.name.endsWith(' / Sign Windows packages') && job.conclusion === 'success') &&
       jobs.some(job => job.name === 'Publish signed GitHub Release' && job.conclusion === 'success')));
}

export async function githubJson(route) {
  const retryDelays = [2000, 5000, 10000];
  for (let attempt = 0; ; attempt++) {
    try {
      return JSON.parse(execFileSync('gh', ['api', 'repos/' + repository + '/' + route],
        {encoding:'utf8', stdio:['ignore','pipe','pipe'], maxBuffer:8 * 1024 * 1024, timeout:30000}));
    } catch (error) {
      const transient = error.code === 'ETIMEDOUT' ||
        /\bEOF\b|TLS handshake timeout|SSL_ERROR_SYSCALL|connection reset|i\/o timeout|HTTP 50[234]/i.test(error.stderr ?? '');
      const delay = retryDelays[attempt];
      if (!transient || delay === undefined) throw error;
      console.warn('GitHub metadata request failed. Retrying in ' + delay / 1000 + 's.');
      await sleep(delay);
    }
  }
}

async function main() {
  const [tag, destination = 'dist', mode] = process.argv.slice(2);
  if (mode && !['local', 'verify-only'].includes(mode)) throw Error('Unknown verification mode');
  const useLocal = mode === 'local';
  if (mode === 'verify-only') {
    if (!/^v\d+\.\d+\.\d+\.\d+$/.test(tag)) throw Error('Expected exact release tag');
    const names = [`NearCast-${tag.slice(1)}-windows-x64.msi`, `NearCast-${tag}-script-tools.zip`].flatMap(name => [name, name + '.sha256']);
    await verifyAssetHashes(resolve(destination), names);
    const id = await verifyPublicAssets(tag, resolve(destination), names, await queryUpdates());
    if (process.env.GITHUB_STEP_SUMMARY) await appendFile(process.env.GITHUB_STEP_SUMMARY,
      `Mosapi ${process.env.MOSAPI_CHANNEL || 'alpha'} update: ${id} (${tag}), four public assets verified.\n`);
    return;
  }
  const gh = (...args) => execFileSync('gh', args, {encoding:'utf8', maxBuffer:8 * 1024 * 1024});
  const release = await githubJson(`releases/tags/${encodeURIComponent(tag ?? '')}`);
  const names = releaseAssets(tag, release);
  let ref = (await githubJson(`git/ref/tags/${tag}`)).object;
  let releaseRunId, signedBuildRunId, toolingCommit, publishedDigests, localArchive;
  while (ref.type === 'tag') {
    const annotation = await githubJson(`git/tags/${ref.sha}`);
    if (!releaseRunId) {
      releaseRunId = annotation.message.match(/^Windows Release run: ([1-9]\d*)$/m)?.[1];
      toolingCommit = annotation.message.match(/^Tooling: ([a-f0-9]{40})$/m)?.[1];
      signedBuildRunId = annotation.message.match(/^Signed build run: ([1-9]\d*)$/m)?.[1];
      localArchive = /^Local signed release: 1$/m.test(annotation.message);
      if (releaseRunId) publishedDigests = tagAssetDigests(annotation.message, release.assets);
    }
    ref = annotation.object;
  }
  if (ref.type !== 'commit' || !/^[a-f0-9]{40}$/.test(ref.sha)) throw Error('Tag does not resolve to commit');
  let verified;
  if (useLocal && (!publishedDigests || (!localArchive && releaseRunId !== process.env.GITHUB_RUN_ID))) {
    throw Error('Local Mosapi assets require verified run provenance and a published tag digest');
  }
  if (releaseRunId) {
    const runPath = 'actions/runs/' + releaseRunId;
    const [run, {jobs}] = await Promise.all([
      githubJson(runPath),
      githubJson(runPath + '/jobs?filter=all&per_page=100')
    ]);
    if (localArchive) {
      const buildJob = toolingCommit === ref.sha && publishedDigests && archivedSignedJob(run, jobs, ref.sha);
      verified = Boolean(buildJob);
      if (useLocal && buildJob) {
        const current = process.env.GITHUB_RUN_ID;
        if (current === releaseRunId) {
          verified = localReleasePublished(run, jobs, ref.sha, toolingCommit);
        } else {
          if (!/^[1-9]\d*$/.test(current ?? '')) throw Error('Expected the current resume run ID');
          const resumePath = 'actions/runs/' + current;
          const [resume, {jobs:resumeJobs}] = await Promise.all([
            githubJson(resumePath), githubJson(resumePath + '/jobs?per_page=100')
          ]);
          verified = resume.head_branch === run.head_branch && resumedLocalPublication(resume, resumeJobs, tag, buildJob);
        }
      }
    } else if (signedBuildRunId) {
      if (!toolingCommit || !publishedDigests || signedBuildRunId === releaseRunId) {
        throw Error('Publication from a prior signed build requires separate runs and immutable asset digests');
      }
      const buildPath = 'actions/runs/' + signedBuildRunId;
      const [buildRun, {jobs:buildJobs}] = await Promise.all([
        githubJson(buildPath),
        githubJson(buildPath + '/jobs?filter=all&per_page=100')
      ]);
      verified = recoveredReleasePublished(run, jobs, ref.sha, toolingCommit, signedBuildRunner(buildRun, buildJobs, ref.sha));
    } else {
      verified = Boolean(toolingCommit) && signedReleasePublished(run, jobs, ref.sha, toolingCommit) &&
        (!useLocal || localReleasePublished(run, jobs, ref.sha, toolingCommit));
    }
  } else {
    const {workflow_runs:runs} = await githubJson('actions/workflows/windows-release.yml/runs?head_sha=' + ref.sha + '&per_page=100');
    verified = runs.some(run => run.head_sha === ref.sha && run.conclusion === 'success');
    const current = runs.find(run => String(run.id) === process.env.GITHUB_RUN_ID && run.head_sha === ref.sha);
    if (!verified && current) {
      const {jobs} = await githubJson('actions/runs/' + current.id + '/jobs?per_page=100');
      verified = jobs.some(job => job.name === 'Build And Release Windows x64' && job.conclusion === 'success');
    }
  }
  if (!verified) throw Error('No successful Windows release validation for exact tag source');

  const updates = await queryUpdates();
  const existing = publicAssets(tag, updates, names, process.env.MOSAPI_CHANNEL || 'alpha');

  const output = resolve(destination);
  const staging = useLocal ? output : await mkdtemp(join(tmpdir(), 'nearcast-mosapi-'));
  try {
    if (!useLocal) {
      gh('release', 'download', tag, '--repo', repository, '--dir', staging,
        ...names.flatMap(name => ['--pattern', name]));
    }
    await verifyAssetHashes(staging, names, publishedDigests);
    await mkdir(output, {recursive:true});
    const notes = (release.body || `NearCast ${tag}`).replace(
      /也不上传 Mosapi。|未上传 Mosapi。|is not uploaded to Mosapi\./g,
      'Published to Mosapi alpha for matched-client testing.');
    if (notes.includes('NEARCAST_CHANGELOG_EOF')) throw Error('Unexpected release-note delimiter');
    if (!useLocal) for (const name of names) await rename(join(staging, name), join(output, name));
    await writeFile(join(output, 'mosapi-changelog.md'), notes.trim() + '\n');
    if (existing) await verifyPublicAssets(tag, output, names, updates);
    if (process.env.GITHUB_OUTPUT) await appendFile(process.env.GITHUB_OUTPUT,
      `already-uploaded=${Boolean(existing)}\n`);
    console.log(`Verified ${tag} at ${ref.sha}: ${names.length} exact assets and checksums`);
  } finally {
    if (!useLocal) {
      if (dirname(resolve(staging)) !== resolve(tmpdir()) || !basename(staging).startsWith('nearcast-mosapi-')) {
        throw Error('Unexpected temporary directory');
      }
      await rm(staging, {recursive:true, force:true});
    }
  }
}
if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) await main();
