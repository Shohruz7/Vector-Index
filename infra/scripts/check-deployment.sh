#!/usr/bin/env bash
# Runs the checks of ADR 0017 on the deployed server through SSM, with a reboot in between, and
# prints one JSON line per check. Run by a human (docs/runbooks/server.md); it creates and destroys
# no AWS resources.
#   infra/scripts/check-deployment.sh | tee deployment.log
set -euo pipefail
export AWS_REGION=us-east-2 AWS_PAGER=""

output() {
  aws cloudformation describe-stacks --stack-name ServerStack \
    --query "Stacks[0].Outputs[?OutputKey=='$1'].OutputValue" --output text
}
instance=$(output InstanceId)
document=$(output CheckDocument)

# AWS refuses commands sent with an `aws login` session itself, so they are sent as the stack's
# role, named in a private copy of the AWS config (ADR 0014, amendment 3).
config=$(mktemp)
trap 'rm -f "$config"' EXIT
cat "${AWS_CONFIG_FILE:-$HOME/.aws/config}" >"$config" 2>/dev/null || true
printf '\n[profile vindex-operator]\nrole_arn = %s\nsource_profile = %s\n' \
  "$(output OperatorRoleArn)" "${AWS_PROFILE:-default}" >>"$config"
ssm() { AWS_CONFIG_FILE="$config" AWS_PROFILE=vindex-operator aws ssm "$@"; }

online() {
  ssm describe-instance-information --filters "Key=InstanceIds,Values=$instance" \
    --query "InstanceInformationList[0].PingStatus" --output text
}
wait_online() {
  for _ in $(seq 60); do
    if [[ "$(online)" == Online ]]; then return; fi
    sleep 5
  done
  echo "the machine doesn't answer through SSM" >&2
  exit 1
}
result() { # result <command id> <field>
  ssm get-command-invocation --command-id "$1" --instance-id "$instance" \
    --query "$2" --output text
}
check() { # check <phase>
  local id status=Pending
  id=$(ssm send-command --instance-ids "$instance" --document-name "$document" \
    --parameters "phase=$1" --query Command.CommandId --output text)
  while [[ "$status" == Pending || "$status" == InProgress || "$status" == Delayed ]]; do
    sleep 5
    status=$(result "$id" Status)
  done
  result "$id" StandardOutputContent
  if [[ "$status" != Success ]]; then
    result "$id" StandardErrorContent >&2
    echo "check '$1' ended with $status" >&2
    exit 1
  fi
}

wait_online
check write
aws ec2 reboot-instances --instance-ids "$instance"
# The server may take 90 s to stop, and SSM shows the machine as online for a while after it is gone.
# The check itself refuses a machine that has not restarted.
for try in 1 2 3; do
  sleep 120
  wait_online
  if (check after-reboot); then break; fi
  if [[ "$try" == 3 ]]; then exit 1; fi
done
echo "all checks passed" >&2
