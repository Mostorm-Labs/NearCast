import {createHash} from 'node:crypto';
import {createReadStream, constants} from 'node:fs';
import {appendFile, copyFile, lstat, mkdir, mkdtemp, readFile, rename, rm, writeFile} from 'node:fs/promises';
import {dirname, join, resolve} from 'node:path';
import {fileURLToPath} from 'node:url';
import {archivedSignedJob, githubJson} from './prepare-mosapi-release.mjs';

const manifestName = 'signed-release.json';
const noticeTitle = 'NearCast signed package manifest';
const sha256 = /^[a-f0-9]{64}$/;
const buildRun = /^[1-9]\d*$/;

export function signedPackageNames(tag) {
  if (!/^v\d+\.\d+\.\d+\.\d+$/.test(tag ?? '')) throw Error('Expected an exact four-part release tag');
  return [
    'NearCast-' + tag + '-windows-x64.zip',
    'NearCast-' + tag + '-windows-x64-symbols.zip',
    'NearCast-' + tag + '-script-tools.zip',
    'NearCast-Tools-' + tag + '-windows-x64.zip',
    'NearCast-' + tag.slice(1) + '-windows-x64.msi',
  ];
}

function archiveFiles(tag) {
  return [...signedPackageNames(tag).flatMap(name => [name, name + '.sha256']), 'release-notes.md'];
}

function validateIdentity({tag, branch, source, runId, runner}, expectedTag) {
  if (tag !== expectedTag || !['main', 'codex-develop'].includes(branch) ||
      !/^[a-f0-9]{40}$/.test(source ?? '') || !buildRun.test(runId ?? '') ||
      typeof runner !== 'string' || !runner.trim() || /[\r\n]/.test(runner)) {
    throw Error('Invalid signed release identity');
  }
}

async function fileHash(path) {
  const hash = createHash('sha256');
  for await (const chunk of createReadStream(path)) hash.update(chunk);
  return hash.digest('hex');
}

async function moveCompleteDirectory(destination, fill) {
  const parent = dirname(destination);
  await mkdir(parent, {recursive:true});
  const staging = await mkdtemp(join(parent, '.nearcast-release-'));
  try {
    await fill(staging);
    await rename(staging, destination);
  } finally {
    await rm(staging, {recursive:true, force:true});
  }
}

export async function archiveSignedRelease(root, input, identity) {
  const {tag} = identity;
  const names = archiveFiles(tag);
  validateIdentity(identity, tag);
  let seal;
  await moveCompleteDirectory(resolve(root, tag), async directory => {
    const hashes = {};
    for (const name of names) {
      const target = join(directory, name);
      await copyFile(join(input, name), target, constants.COPYFILE_EXCL);
      hashes[name] = await fileHash(target);
    }
    for (const name of signedPackageNames(tag)) {
      const sidecar = await readFile(join(directory, name + '.sha256'), 'ascii');
      if (sidecar.trimEnd().toLowerCase() !== (hashes[name] + '  ' + name).toLowerCase()) {
        throw Error('Signed package checksum does not match: ' + name);
      }
    }
    const bytes = JSON.stringify({...identity, hashes}) + '\n';
    await writeFile(join(directory, manifestName), bytes, {flag:'wx'});
    seal = createHash('sha256').update(bytes).digest('hex');
  });
  return seal;
}

export async function readSignedRelease(root, tag) {
  const names = archiveFiles(tag);
  const directory = resolve(root, tag);
  if (!(await lstat(directory)).isDirectory()) throw Error('Expected a local signed release directory');
  const bytes = await readFile(join(directory, manifestName));
  const manifest = JSON.parse(bytes);
  validateIdentity(manifest, tag);
  if (!manifest.hashes || Object.keys(manifest.hashes).length !== names.length ||
      names.some(name => !sha256.test(manifest.hashes[name] ?? ''))) throw Error('Invalid signed release manifest');
  return {directory, manifest, seal:createHash('sha256').update(bytes).digest('hex')};
}

export async function restoreSignedRelease({directory, manifest}, output) {
  await moveCompleteDirectory(resolve(output), async staging => {
    for (const name of archiveFiles(manifest.tag)) {
      const target = join(staging, name);
      await copyFile(join(directory, name), target, constants.COPYFILE_EXCL);
      if (await fileHash(target) !== manifest.hashes[name]) throw Error('Archived file digest does not match: ' + name);
    }
  });
}

async function verifyArchiveOrigin(manifest, seal) {
  const path = 'actions/runs/' + manifest.runId;
  const [run, {jobs}] = await Promise.all([githubJson(path), githubJson(path + '/jobs?per_page=100')]);
  const job = archivedSignedJob(run, jobs, manifest.source);
  if (!job || run.status !== 'completed' || run.head_branch !== manifest.branch ||
      job.runner_name !== manifest.runner || job.runner_name !== process.env.RUNNER_NAME) {
    throw Error('Release archive must come from the original signing host and a completed signed build');
  }
  for (let page=1; ; page++) {
    const annotations = await githubJson('check-runs/' + job.id + '/annotations?per_page=100&page=' + page);
    if (annotations.some(annotation => annotation.annotation_level === 'notice' &&
        annotation.title === noticeTitle && annotation.message.trim() === manifest.tag + ' ' + seal)) return;
    if (annotations.length < 100) throw Error('No matching signed package manifest in the original GitHub run');
  }
}

async function main() {
  const [operation, tag] = process.argv.slice(2);
  const {GITHUB_REF_NAME, GITHUB_RUN_ID, RUNNER_NAME, LOCALAPPDATA, GITHUB_ENV} = process.env;
  if (!LOCALAPPDATA || !GITHUB_ENV || !RUNNER_NAME) throw Error('Expected the Windows release runner environment');
  const root = resolve(LOCALAPPDATA, 'NearCastReleaseCI', 'signed-releases');
  if (operation === 'save') {
    const identity = {tag, branch:process.env.SOURCE_BRANCH, source:process.env.SOURCE_COMMIT, runId:GITHUB_RUN_ID, runner:RUNNER_NAME};
    const seal = await archiveSignedRelease(root, 'dist', identity);
    console.log('::notice file=.github/workflows/windows-release.yml,line=1,title=' + noticeTitle + '::' + tag + ' ' + seal);
    await appendFile(GITHUB_ENV, 'LOCAL_SIGNED_BUILD_RUN_ID=' + identity.runId + '\n');
  } else if (operation === 'restore') {
    const archive = await readSignedRelease(root, tag);
    const {manifest} = archive;
    if (process.env.NEARCAST_RESUME_RUN_ID && manifest.runId !== process.env.NEARCAST_RESUME_RUN_ID) {
      throw Error('The local signed archive belongs to a different original run');
    }
    if (manifest.branch !== GITHUB_REF_NAME) throw Error('Dispatch this resume from ' + manifest.branch);
    await verifyArchiveOrigin(manifest, archive.seal);
    await restoreSignedRelease(archive, 'dist');
    const development = manifest.branch === 'codex-develop';
    await appendFile(GITHUB_ENV, [
      'RELEASE_TAG=' + tag, 'SOURCE_BRANCH=' + manifest.branch, 'SOURCE_COMMIT=' + manifest.source,
      'LOCAL_SIGNED_BUILD_RUN_ID=' + manifest.runId, 'PRERELEASE=' + development, 'MAKE_LATEST=' + !development,
      'MOSAPI_CHANNEL=alpha',
    ].join('\n') + '\n');
  } else if (operation === 'complete') {
    const {directory, manifest} = await readSignedRelease(root, tag);
    if (manifest.runId !== process.env.LOCAL_SIGNED_BUILD_RUN_ID || manifest.runner !== RUNNER_NAME) {
      throw Error('Unexpected completed release archive');
    }
    await rm(directory, {recursive:true});
  } else throw Error('Expected save, restore or complete');
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) await main();
