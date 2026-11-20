#!/usr/bin/env bash
set -euo pipefail

[[ "$RELEASE_TAG" =~ ^v[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+$ ]]
[[ "$SOURCE_COMMIT" =~ ^[0-9a-f]{40}$ ]]
git check-ref-format "refs/heads/$SOURCE_BRANCH"

packages=(
  "NearCast-$RELEASE_TAG-windows-x64.zip"
  "NearCast-$RELEASE_TAG-windows-x64-symbols.zip"
  "NearCast-$RELEASE_TAG-script-tools.zip"
  "NearCast-${RELEASE_TAG#v}-windows-x64.msi"
)
assets=()
for package in "${packages[@]}"; do
  (cd dist && sha256sum --check --strict "$package.sha256")
  assets+=("dist/$package" "dist/$package.sha256")
done

remote_source=$(git ls-remote --refs origin "refs/heads/$SOURCE_BRANCH")
if [[ "$remote_source" != "$SOURCE_COMMIT"$'\t'"refs/heads/$SOURCE_BRANCH" ]]; then
  echo 'The release source branch advanced or disappeared during the build.' >&2
  exit 1
fi

tag_ref="refs/tags/$RELEASE_TAG"
tag_message=$(printf 'NearCast %s\n\nWindows Release run: %s\nTooling: %s' \
  "$RELEASE_TAG" "$GITHUB_RUN_ID" "$GITHUB_SHA")
remote_tag=$(git ls-remote --refs origin "$tag_ref")
if [[ -z "$remote_tag" ]]; then
  git fetch --no-tags origin "$SOURCE_COMMIT"
  git config user.name 'github-actions[bot]'
  git config user.email '41898282+github-actions[bot]@users.noreply.github.com'
  git tag -a "$RELEASE_TAG" "$SOURCE_COMMIT" -m "$tag_message"
  git push origin "$tag_ref"
else
  git fetch origin "$tag_ref:$tag_ref"
  if [[ "$(git rev-parse "$tag_ref^{commit}")" != "$SOURCE_COMMIT" || \
        "$(git for-each-ref --format='%(contents)' "$tag_ref")" != "$tag_message" ]]; then
    echo 'The immutable release tag belongs to a different source or workflow run.' >&2
    exit 1
  fi
fi

if ! draft=$(gh release view "$RELEASE_TAG" --json isDraft --jq .isDraft 2>/dev/null); then
  flags=()
  if [[ "$PRERELEASE" == 'true' ]]; then flags+=(--prerelease); fi
  gh release create "$RELEASE_TAG" --draft --verify-tag --generate-notes \
    --notes-file dist/release-notes.md "${flags[@]}"
  draft=true
fi

if [[ "$draft" == 'true' ]]; then
  gh release upload "$RELEASE_TAG" "${assets[@]}" --clobber
fi
release_id=$(gh release view "$RELEASE_TAG" --json databaseId --jq .databaseId)
remote_assets=$(gh api "repos/$GITHUB_REPOSITORY/releases/$release_id/assets?per_page=100")
[[ "$(jq length <<< "$remote_assets")" -eq "${#assets[@]}" ]]
for asset in "${assets[@]}"; do
  expected="sha256:$(sha256sum "$asset" | cut -d ' ' -f 1)"
  remote_digest=$(jq -r --arg name "${asset##*/}" '.[] | select(.name == $name and .state == "uploaded") | .digest' <<< "$remote_assets")
  [[ "$remote_digest" == "$expected" ]] || { echo "Release asset differs: $asset" >&2; exit 1; }
done

if [[ "$draft" == 'true' ]]; then
  gh release edit "$RELEASE_TAG" --draft=false --latest="$MAKE_LATEST"
fi
gh release view "$RELEASE_TAG" --json url --jq .url
