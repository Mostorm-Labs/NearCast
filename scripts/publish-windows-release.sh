#!/usr/bin/env bash
set -euo pipefail

[[ "$RELEASE_TAG" =~ ^v[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+$ ]]
[[ "$SOURCE_COMMIT" =~ ^[0-9a-f]{40}$ ]]
git check-ref-format "refs/heads/$SOURCE_BRANCH"

packages=(
  "NearCast-$RELEASE_TAG-windows-x64.zip"
  "NearCast-$RELEASE_TAG-windows-x64-symbols.zip"
  "NearCast-$RELEASE_TAG-script-tools.zip"
  "NearCast-Tools-$RELEASE_TAG-windows-x64.zip"
  "NearCast-${RELEASE_TAG#v}-windows-x64.msi"
)
assets=()
for package in "${packages[@]}"; do
  (cd dist && sha256sum --check --strict "$package.sha256")
  assets+=("dist/$package" "dist/$package.sha256")
done

declare -A expected_digests
tag_digests=()
for asset in "${assets[@]}"; do
  name=${asset##*/}
  digest=$(sha256sum "$asset" | cut -d ' ' -f 1)
  expected_digests[$name]="sha256:$digest"
  tag_digests+=("Asset SHA256: $digest  $name")
done

if ! draft=$(gh release view "$RELEASE_TAG" --json isDraft --jq .isDraft 2>&1); then
  case "$draft" in
    *"release not found"*|*"HTTP 404"*) draft=missing ;;
    *) printf '%s\n' "$draft" >&2; exit 1 ;;
  esac
fi
[[ "$draft" == true || "$draft" == false || "$draft" == missing ]]

local_build_run="${LOCAL_SIGNED_BUILD_RUN_ID:-}"
if [[ -n "$local_build_run" ]]; then
  [[ "$local_build_run" =~ ^[1-9][0-9]*$ ]]
  [[ "$SOURCE_BRANCH" == main || "$SOURCE_BRANCH" == codex-develop ]]
fi

# Source approval is required until publication. An existing release is
# checked against the immutable tag and digests before continuing to Mosapi.
if [[ "$draft" != false || -z "$local_build_run" ]]; then
  branch_ref="refs/heads/$SOURCE_BRANCH"
  remote_source=$(git ls-remote --refs origin "$branch_ref")
  if [[ "$remote_source" != "$SOURCE_COMMIT"$'\t'"$branch_ref" ]]; then
    if [[ -z "$local_build_run" || "$SOURCE_BRANCH" != codex-develop || -z "$remote_source" ]]; then
      echo 'The release source branch advanced or disappeared during the build.' >&2
      exit 1
    fi
    git fetch --no-tags origin "$branch_ref"
    git merge-base --is-ancestor "$SOURCE_COMMIT" FETCH_HEAD || {
      echo 'The validated source is no longer in codex-develop history.' >&2
      exit 1
    }
  fi
fi

tag_ref="refs/tags/$RELEASE_TAG"
tag_message=$(
  printf 'NearCast %s\n\n' "$RELEASE_TAG"
  if [[ -n "$local_build_run" ]]; then
    printf 'Windows Release run: %s\nTooling: %s\nLocal signed release: 1\n\n' "$local_build_run" "$SOURCE_COMMIT"
  else
    printf 'Windows Release run: %s\nTooling: %s\n\n' "$GITHUB_RUN_ID" "$GITHUB_SHA"
  fi
  printf '%s\n' "${tag_digests[@]}"
)
remote_tag=$(git ls-remote --refs origin "$tag_ref")
if [[ -z "$remote_tag" ]]; then
  [[ "$draft" == missing ]] || { echo 'Release exists without the expected tag.' >&2; exit 1; }
  git fetch --no-tags origin "$SOURCE_COMMIT"
  git config user.name 'github-actions[bot]'
  git config user.email '41898282+github-actions[bot]@users.noreply.github.com'
  git tag -a "$RELEASE_TAG" "$SOURCE_COMMIT" -m "$tag_message"
  git push origin "$tag_ref"
else
  git fetch origin "$tag_ref:$tag_ref"
  if [[ "$(git rev-parse "$tag_ref^{commit}")" != "$SOURCE_COMMIT" ||
        "$(git for-each-ref --format='%(contents)' "$tag_ref")" != "$tag_message" ]]; then
    echo 'The release tag differs from this exact signed batch.' >&2
    exit 1
  fi
fi

if [[ "$draft" == missing ]]; then
  flags=()
  if [[ "$PRERELEASE" == 'true' ]]; then flags+=(--prerelease); fi
  gh release create "$RELEASE_TAG" --draft --verify-tag --generate-notes \
    --notes-file dist/release-notes.md "${flags[@]}"
  draft=true
fi

release_id=$(gh release view "$RELEASE_TAG" --json databaseId --jq .databaseId)
declare -A remote_digests
read_release_assets() {
  local list name state digest
  list=$(gh api "repos/$GITHUB_REPOSITORY/releases/$release_id/assets?per_page=100" \
    --jq '.[] | [.name, .state, .digest // ""] | @tsv')
  remote_digests=()
  if [[ -z "$list" ]]; then return; fi
  while IFS=$'\t' read -r name state digest; do
    [[ -n "$name" && -n "${expected_digests[$name]+set}" && -z "${remote_digests[$name]+set}" ]] || {
      echo "Unexpected or duplicate release asset: $name" >&2
      exit 1
    }
    remote_digests[$name]=
    if [[ "$state" == uploaded ]]; then remote_digests[$name]=$digest; fi
  done <<< "$list"
}

read_release_assets
if [[ "$draft" == 'true' ]]; then
  pending=()
  for asset in "${assets[@]}"; do
    name=${asset##*/}
    if [[ "${remote_digests[$name]-}" != "${expected_digests[$name]}" ]]; then pending+=("$asset"); fi
  done
  if [[ "${#pending[@]}" -gt 0 ]]; then
    gh release upload "$RELEASE_TAG" "${pending[@]}" --clobber
    read_release_assets
  fi
fi
[[ "${#remote_digests[@]}" -eq "${#assets[@]}" ]]
for asset in "${assets[@]}"; do
  name=${asset##*/}
  [[ "${remote_digests[$name]-}" == "${expected_digests[$name]}" ]] || { echo "Release asset differs: $asset" >&2; exit 1; }
done

if [[ "$draft" == 'true' ]]; then
  gh release edit "$RELEASE_TAG" --draft=false --latest="$MAKE_LATEST"
fi
release=$(gh release view "$RELEASE_TAG" --json url,isDraft,isPrerelease,publishedAt \
  --jq '[.url, .isDraft, .isPrerelease, .publishedAt] | @tsv')
IFS=$'\t' read -r release_url is_draft is_prerelease published_at <<< "$release"
printf '%s\n' "$release_url"

# A resumed publication may find a release that has already become public.
if [[ "$draft" == 'true' && "$SOURCE_BRANCH" == main && "$PRERELEASE" == 'false' &&
      "$is_draft" == 'false' && "$is_prerelease" == 'false' && -n "$published_at" && -n "${GITHUB_OUTPUT:-}" ]]; then
  printf 'formal-release-url=%s\n' "$release_url" >> "$GITHUB_OUTPUT"
fi
