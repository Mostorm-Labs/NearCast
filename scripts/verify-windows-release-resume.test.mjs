import { strict as assert } from 'node:assert';
import { test } from 'node:test';
import { selectUnsignedArtifact } from './verify-windows-release-resume.mjs';

const sha = 'c'.repeat(40);
const args = { runId: '123', source: sha, version: '1.0.12' };
const fixture = () => ({
  run: {
    id: 123, event: 'workflow_dispatch', path: '.github/workflows/windows-release.yml',
    status: 'completed', head_branch: 'codex-develop', head_sha: sha
  },
  jobs: [{
    name: 'Build and validate Windows x64', conclusion: 'success',
    steps: [
      { name: 'Test', conclusion: 'success' },
      { name: 'Transfer validated packages to the signer', conclusion: 'success' }
    ]
  }],
  artifacts: [{
    id: 456, name: 'nearcast-unsigned-v1.0.12.223', expired: false,
    size_in_bytes: 136421602, digest: 'sha256:' + 'a'.repeat(64)
  }],
  branchSha: sha
});

test('selects the uniquely validated unsigned archive for the exact published source', () => {
  assert.deepEqual(selectUnsignedArtifact(args, fixture()), { id: '456', tag: 'v1.0.12.223' });
});

test('rejects an expired or ambiguous artifact', () => {
  const expired = fixture();
  expired.artifacts[0].expired = true;
  assert.throws(() => selectUnsignedArtifact(args, expired), /unexpired unsigned artifact/);
  const ambiguous = fixture();
  ambiguous.artifacts.push({ ...ambiguous.artifacts[0], id: 457 });
  assert.throws(() => selectUnsignedArtifact(args, ambiguous), /unexpired unsigned artifact/);
});

test('rejects recovery after the source branch tip moves or validation was incomplete', () => {
  const moved = fixture();
  moved.branchSha = 'd'.repeat(40);
  assert.throws(() => selectUnsignedArtifact(args, moved), /exact current codex-develop/);
  const failed = fixture();
  failed.jobs[0].steps[0].conclusion = 'failure';
  assert.throws(() => selectUnsignedArtifact(args, failed), /passed Windows build, tests and artifact transfer/);
});

test('refuses to re-sign a release that already has signed output', () => {
  const signed = fixture();
  signed.jobs.push({ name: 'Sign Windows Release / Sign Windows packages', conclusion: 'success' });
  assert.throws(() => selectUnsignedArtifact(args, signed), /already signed or published/);
});
