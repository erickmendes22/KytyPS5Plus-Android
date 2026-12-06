#!/usr/bin/env bash
# Run the pinned Gradle wrapper. Retry only observed transient transport errors.
set -euo pipefail
route=${KYTY_MAVEN_CENTRAL_ROUTE:-google}
case "$route" in google|central) ;; *) echo "Invalid Maven Central route" >&2; exit 2;; esac
log=$(mktemp)
trap 'rm -f "$log"' EXIT
for attempt in 1 2 3; do
    echo "Gradle attempt $attempt/3 (Maven Central route: $route)"
    set +e
    KYTY_MAVEN_CENTRAL_ROUTE="$route" ./gradlew --console=plain "$@" 2>&1 | tee "$log"
    rc=${PIPESTATUS[0]}
    set -e
    if [ "$rc" -eq 0 ]; then
        if [ -n "${GITHUB_ENV:-}" ]; then
            printf 'KYTY_MAVEN_CENTRAL_ROUTE=%s\n' "$route" >> "$GITHUB_ENV"
        fi
        exit 0
    fi
    if [ "$attempt" -eq 3 ] || ! grep -Eqi 'Received status code (429|500|502|503|504)([^0-9]|$)|HTTP[^[:alnum:]]+(429|500|502|503|504)([^0-9]|$)|Too Many Requests|Connection reset|Connect timed out|Read timed out|Temporary failure in name resolution|Remote host terminated the handshake' "$log"; then
        exit "$rc"
    fi
    # Gradle binds a module to the repository that supplied its metadata. Switch
    # the selected Central URL on the next invocation instead of appending a mirror.
    if [ "$route" = google ]; then route=central; else route=google; fi
    sleep "$((attempt * 5))"
done
exit 1
