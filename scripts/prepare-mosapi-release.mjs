import {execFileSync} from 'node:child_process';
import {createHash} from 'node:crypto';
import {mkdir, mkdtemp, readFile, rename, rm, writeFile} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {basename, dirname, join, resolve} from 'node:path';
import {fileURLToPath} from 'node:url';

const repository = 'Mostorm-Labs/NearCast';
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

export async function verifyAssetHashes(directory, names) {
  for (const name of names.filter(name => !name.endsWith('.sha256'))) {
    if (basename(name) !== name || /[\\/]/.test(name)) throw Error('Invalid asset name');
    const checksum = (await readFile(join(directory, name + '.sha256'), 'utf8')).trim();
    const match = checksum.match(/^([a-f0-9]{64})\s+\*?(.+)$/i);
    if (!match || match[2] !== name) throw Error('Checksum filename differs: ' + name);
    const actual = createHash('sha256').update(await readFile(join(directory, name))).digest('hex');
    if (actual !== match[1].toLowerCase()) throw Error('SHA256 mismatch: ' + name);
  }
}

async function main() {
  const [tag, destination = 'dist'] = process.argv.slice(2);
  const gh = (...args) => execFileSync('gh', args, {encoding:'utf8', maxBuffer:8 * 1024 * 1024});
  const api = route => JSON.parse(gh('api', `repos/${repository}/${route}`));
  const release = api(`releases/tags/${encodeURIComponent(tag ?? '')}`);
  const names = releaseAssets(tag, release);
  let ref = api(`git/ref/tags/${tag}`).object;
  while (ref.type === 'tag') ref = api(`git/tags/${ref.sha}`).object;
  if (ref.type !== 'commit' || !/^[a-f0-9]{40}$/.test(ref.sha)) throw Error('Tag does not resolve to commit');
  const runs = api(`actions/workflows/windows-release.yml/runs?head_sha=${ref.sha}&per_page=100`).workflow_runs;
  let verified = runs.some(run => run.head_sha === ref.sha && run.conclusion === 'success');
  const current = runs.find(run => String(run.id) === process.env.GITHUB_RUN_ID && run.head_sha === ref.sha);
  if (!verified && current) {
    verified = api(`actions/runs/${current.id}/jobs?per_page=100`).jobs.some(job =>
      job.name === 'Build And Release Windows x64' && job.conclusion === 'success');
  }
  if (!verified) throw Error('No successful Windows release validation for exact tag source');

  const response = await fetch('https://mosapi.auditoryworks.co/v1/updates/product/nearcast-rx-windows?limit=1000');
  if (!response.ok) throw Error('Cannot check existing Mosapi updates: ' + response.status);
  const updates = await response.json();
  if (!Array.isArray(updates.data)) throw Error('Unknown public Mosapi update response');
  if (updates.data.some(item => String((item.attributes ?? item).version).replace(/^v/, '') === tag.slice(1)))
    throw Error('Mosapi version already exists; inspect it instead of creating a duplicate');

  const staging = await mkdtemp(join(tmpdir(), 'nearcast-mosapi-'));
  try {
    gh('release', 'download', tag, '--repo', repository, '--dir', staging,
      ...names.flatMap(name => ['--pattern', name]));
    await verifyAssetHashes(staging, names);
    const output = resolve(destination);
    await mkdir(output, {recursive:true});
    const notes = (release.body || `NearCast ${tag}`).replace(
      /也不上传 Mosapi。|未上传 Mosapi。|is not uploaded to Mosapi\./g,
      'Published to Mosapi alpha for matched-client testing.');
    if (notes.includes('NEARCAST_CHANGELOG_EOF')) throw Error('Unexpected release-note delimiter');
    for (const name of names) await rename(join(staging, name), join(output, name));
    await writeFile(join(output, 'mosapi-changelog.md'), notes.trim() + '\n');
    console.log(`Verified ${tag} at ${ref.sha}: ${names.length} exact assets and checksums`);
  } finally {
    if (dirname(resolve(staging)) !== resolve(tmpdir()) || !basename(staging).startsWith('nearcast-mosapi-'))
      throw Error('Unexpected temporary directory');
    await rm(staging, {recursive:true, force:true});
  }
}
if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) await main();
