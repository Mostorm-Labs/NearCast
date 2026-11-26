import { run } from '@tauri-apps/cli';
import { currentVersion } from '../../scripts/build-version.mjs';

const { semver } = await currentVersion();
await run(['build', '--config', JSON.stringify({ version: semver }), ...process.argv.slice(2)], 'npm run tauri:build');
