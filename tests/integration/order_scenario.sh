#!/usr/bin/env bash
# End-to-end REST scenario against a running docker compose stack.
#
# Covers: registration (including a duplicate and a maximum-length display
# name), personal project, catalog, order creation with
# Idempotency-Key, idempotent replay, provisioning on the mock provider up to
# READY, VM and event history, RBAC (403 for a USER on /admin/users) and the
# account-safety rules of PATCH /admin/users/{id} (409 LAST_ADMIN and
# 409 SELF_DISABLE_FORBIDDEN).
#
# Usage:
#   docker compose up -d --build
#   bash tests/integration/order_scenario.sh
#
# The LAST_ADMIN check needs the test account to be the only active ADMIN, so
# run it against a fresh stack (CI does). Other variables:
#   API_URL=http://localhost:8080/api/v1
set -euo pipefail

API_URL=${API_URL:-http://localhost:8080/api/v1}
# /health/* and /metrics are served from the root, not under /api/v1.
BASE_URL=${BASE_URL:-${API_URL%/api/v1}}
ROOT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
BODY=$(mktemp)
trap 'rm -f "$BODY"' EXIT

PY=$(command -v python3 || command -v python || true)
if [ -z "$PY" ]; then
    echo "python3 is required to parse JSON responses" >&2
    exit 2
fi

failures=0
pass() { printf '  ok   %s\n' "$1"; }
fail() { printf '  FAIL %s\n' "$1" >&2; failures=$((failures + 1)); }
check_eq() {
    if [ "$2" = "$3" ]; then pass "$1"; else fail "$1: expected [$2], got [$3]"; fi
}

jget() {
    "$PY" - "$BODY" "$1" <<'PY'
import json, sys
with open(sys.argv[1]) as handle:
    value = json.load(handle)
for part in sys.argv[2].split('.'):
    value = value[int(part)] if isinstance(value, list) else value[part]
print(value if isinstance(value, str) else json.dumps(value))
PY
}

jcontains() {
    "$PY" - "$BODY" "$1" <<'PY'
import json, sys
with open(sys.argv[1]) as handle:
    print('yes' if sys.argv[2] in json.dumps(json.load(handle)) else 'no')
PY
}

http() { # method path [token] [json body] [extra header]...
    local method=$1 path=$2 token=${3:-} data=${4:-}
    if [ $# -ge 4 ]; then shift 4; else shift $#; fi
    local args=(-sS -o "$BODY" -w '%{http_code}' -X "$method" -H 'Accept: application/json')
    [ -n "$token" ] && args+=(-H "Authorization: Bearer $token")
    [ -n "$data" ] && args+=(-H 'Content-Type: application/json' --data "$data")
    while [ $# -gt 0 ]; do args+=(-H "$1"); shift; done
    STATUS=$(curl "${args[@]}" "$API_URL$path")
}

sql() { ( cd "$ROOT_DIR" && docker compose exec -T postgres psql -U vmaas -d vmaas -qAt -c "$1" < /dev/null ); }

echo "Waiting for $BASE_URL/health/ready"
code=""
for _ in $(seq 1 90); do
    code=$(curl -s -o /dev/null -w '%{http_code}' "$BASE_URL/health/ready" || true)
    [ "$code" = 200 ] && break
    sleep 2
done
check_eq "readiness" 200 "$code"

SUFFIX="$(date +%s)-$RANDOM"
EMAIL="integration-$SUFFIX@example.local"
PASSWORD='Integration123!'
DISPLAY="Integration $SUFFIX"
http POST /auth/register "" \
    "{\"email\":\"$EMAIL\",\"password\":\"$PASSWORD\",\"displayName\":\"$DISPLAY\"}"
check_eq "register" 201 "$STATUS"
TOKEN=$(jget accessToken)
USER_ID=$(jget user.id)

http GET /projects "$TOKEN"
check_eq "list projects" 200 "$STATUS"
PROJECT_ID=$(jget items.0.id)
PROJECT_NAME=$(jget items.0.name)
case "$PROJECT_NAME" in
    *" #$USER_ID") fail "personal project got an id suffix without a name conflict" ;;
    *) pass "personal project keeps the natural name" ;;
esac

# projects.name is unique, display names are not: a second account with the same
# display name must still register and get its own, differently named project.
EMAIL2="integration-$SUFFIX-b@example.local"
http POST /auth/register "" \
    "{\"email\":\"$EMAIL2\",\"password\":\"$PASSWORD\",\"displayName\":\"$DISPLAY\"}"
check_eq "register with a duplicate display name" 201 "$STATUS"
TOKEN2=$(jget accessToken)
http GET /projects "$TOKEN2"
check_eq "second account lists its personal project" 200 "$STATUS"
SECOND_PROJECT_NAME=$(jget items.0.name)
if [ "$SECOND_PROJECT_NAME" != "$PROJECT_NAME" ]; then
    pass "personal project names are unique"
else
    fail "personal project names collide: $SECOND_PROJECT_NAME"
fi

# display_name is VARCHAR(120) and so is projects.name: the longest accepted
# display name must be truncated to fit, for both the free and the taken name.
LONG_DISPLAY=$(printf 'x%.0s' {1..120})
EMAIL3="integration-$SUFFIX-c@example.local"
http POST /auth/register "" \
    "{\"email\":\"$EMAIL3\",\"password\":\"$PASSWORD\",\"displayName\":\"$LONG_DISPLAY\"}"
check_eq "register with a 120-character display name" 201 "$STATUS"
LONG_USER_ID=$(jget user.id)
check_eq "120-character display name is truncated to the column limit" 120 \
    "$(sql "SELECT length(name) FROM projects WHERE created_by=$LONG_USER_ID")"

EMAIL4="integration-$SUFFIX-d@example.local"
http POST /auth/register "" \
    "{\"email\":\"$EMAIL4\",\"password\":\"$PASSWORD\",\"displayName\":\"$LONG_DISPLAY\"}"
check_eq "duplicate 120-character display name still registers" 201 "$STATUS"
LONG_USER_ID2=$(jget user.id)
check_eq "fallback name with id fits the column limit" yes \
    "$(sql "SELECT CASE WHEN length(name)<=120 AND name LIKE '% #$LONG_USER_ID2' THEN 'yes' ELSE 'no' END FROM projects WHERE created_by=$LONG_USER_ID2")"

http GET /catalog/flavors "$TOKEN"
check_eq "list flavors" 200 "$STATUS"
FLAVOR_ID=$(jget items.0.id)
FLAVOR_NAME=$(jget items.0.name)

http GET /catalog/images "$TOKEN"
check_eq "list images" 200 "$STATUS"
IMAGE_ID=$(jget items.0.id)

IDEMPOTENCY="integration-order-$RANDOM"
ORDER_BODY="{\"imageId\":$IMAGE_ID,\"flavorId\":$FLAVOR_ID,\"vmName\":\"integration-vm-$RANDOM\"}"
http POST "/projects/$PROJECT_ID/orders" "$TOKEN" "$ORDER_BODY" "Idempotency-Key: $IDEMPOTENCY"
check_eq "create order" 202 "$STATUS"
ORDER_ID=$(jget orderId)
ORDER_CORRELATION=$(jget correlationId)
check_eq "order starts PENDING" PENDING "$(jget state)"

http POST "/projects/$PROJECT_ID/orders" "$TOKEN" "$ORDER_BODY" "Idempotency-Key: $IDEMPOTENCY"
check_eq "idempotent replay" 200 "$STATUS"
check_eq "replay returns the same order" "$ORDER_ID" "$(jget orderId)"
check_eq "replay is flagged" true "$(jget idempotentReplay)"

state=""
deadline=$((SECONDS + 240))
while [ $SECONDS -lt $deadline ]; do
    http GET "/orders/$ORDER_ID" "$TOKEN"
    state=$(jget state)
    [ "$state" = READY ] && break
    [ "$state" = FAILED ] && break
    sleep 3
done
check_eq "order reaches READY on the mock provider" READY "$state"

http GET "/orders/$ORDER_ID" "$TOKEN"
check_eq "order details" 200 "$STATUS"
check_eq "order belongs to the personal project" "$PROJECT_ID" "$(jget projectId)"
check_eq "order keeps the correlation id" "$ORDER_CORRELATION" "$(jget correlationId)"
check_eq "flavor is echoed back" "$FLAVOR_NAME" "$(jget flavor.name)"
if [ -n "$(jget providerVmId)" ]; then pass "provider vm id is recorded"; else fail "provider vm id is empty"; fi

http GET "/orders/$ORDER_ID/events" "$TOKEN"
check_eq "order events" 200 "$STATUS"
check_eq "event ORDER_CREATED" yes "$(jcontains ORDER_CREATED)"
check_eq "event VM_PROVISIONED" yes "$(jcontains VM_PROVISIONED)"

http GET /admin/users "$TOKEN"
check_eq "USER is refused on /admin/users" 403 "$STATUS"
check_eq "refusal code" FORBIDDEN "$(jget code)"

sql "INSERT INTO user_roles(user_id,role_id) SELECT $USER_ID,id FROM roles WHERE code='ADMIN' ON CONFLICT DO NOTHING" >/dev/null
active_admins=$(sql "SELECT count(*) FROM users u JOIN user_roles ur ON ur.user_id=u.id JOIN roles r ON r.id=ur.role_id WHERE r.code='ADMIN' AND u.status='ACTIVE'")
if [ "$active_admins" != 1 ]; then
    fail "LAST_ADMIN check needs exactly one active ADMIN, found $active_admins; run against a fresh stack"
else
    http GET /admin/users "$TOKEN"
    check_eq "promoted account reads /admin/users" 200 "$STATUS"
    check_eq "promoted account is ADMIN" yes "$(jcontains ADMIN)"

    http PATCH "/admin/users/$USER_ID" "$TOKEN" '{"roles":["USER"]}'
    check_eq "last ADMIN cannot drop the role" 409 "$STATUS"
    check_eq "last ADMIN error code" LAST_ADMIN "$(jget code)"

    http PATCH "/admin/users/$USER_ID" "$TOKEN" '{"status":"DISABLED"}'
    check_eq "admin cannot disable their own account" 409 "$STATUS"
    check_eq "self-disable error code" SELF_DISABLE_FORBIDDEN "$(jget code)"

    http GET /admin/users "$TOKEN"
    check_eq "failed changes keep the ADMIN role" yes "$(jcontains ADMIN)"
fi

echo
if [ "$failures" -eq 0 ]; then
    echo "integration scenario passed (order $ORDER_ID)"
    exit 0
fi
echo "$failures check(s) failed (order $ORDER_ID)"
exit 1
