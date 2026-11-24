import {execFileSync} from 'node:child_process';
import {resolve} from 'node:path';
import {setTimeout as sleep} from 'node:timers/promises';
import {fileURLToPath} from 'node:url';

const retryDelaysMs = [12_000, 24_000];

export async function readRemoteGit(args, cwd = process.cwd()) {
  const operation = args[0];
  if (operation !== 'fetch' && operation !== 'ls-remote') {
    throw Error('Expected a remote Git fetch or ls-remote');
  }

  for (let attempt = 0; ; attempt++) {
    try {
      return execFileSync('git', args, {cwd, encoding: 'utf8', stdio: ['ignore', 'pipe', 'pipe']});
    } catch (error) {
      const delay = retryDelaysMs[attempt];
      if (delay === undefined || !String(error.stderr).includes('SSL_ERROR_SYSCALL')) throw error;
      console.warn(`Git ${operation} TLS connection failed. Retrying in ${delay / 1000}s.`);
      await sleep(delay);
    }
  }
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  process.stdout.write(await readRemoteGit(process.argv.slice(2)));
}
