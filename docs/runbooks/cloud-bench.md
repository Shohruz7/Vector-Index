# Runbook: cloud benchmarks (c7i + c7g)

Design: [ADR 0014](../adr/0014-cloud-benchmark-infrastructure.md). **Everything below costs money** except the dry run, and only a human runs it. Region: us-east-2.

Two stacks: `BenchBaseStack` (bucket, budget, alerts) is deployed once and kept. `BenchStack` (network and two machines) exists only during a run.

## First-time setup
1. Install the AWS CLI, Node 24 or newer and uv. Sign in with short-lived credentials (for example `aws configure sso`); don't create long-lived keys.
2. `cd infra && npm ci`
3. Bootstrap CDK once for the account: `npx cdk bootstrap aws://<account-id>/us-east-2`
4. Deploy the kept stack: `make bench-base ALERT_EMAIL=you@example.com`. Confirm the subscription in the email AWS sends, or no alert arrives.
5. In the Billing console, activate the cost allocation tag `project` (it can take a day to appear). **Until then the budget reads $0.**
6. Check the on-demand vCPU quota is at least 16: Service Quotas → EC2 → "Running On-Demand Standard instances". New accounts may have less.
7. Check the current prices of c7i.2xlarge and c7g.2xlarge against `MACHINES` in `bench/cloud.py`.

## Before each run
- Commit and push: the machines clone from GitHub, and `cloud.py` refuses an unpushed commit or a dirty tree.
- `make data`, so the dataset archives are present.
- `python3 bench/cloud.py run --grid <grid> --dataset <dataset> --dry-run`

## The first run ever
Use the small grid and a short time cap:

    python3 bench/cloud.py run --grid siftsmall-smoke --dataset siftsmall --max-hours 2

It is the first real test of permissions, boot and SSM. Afterwards check by hand:
- both machines reached "terminated" on their own, and `BenchStack` is gone;
- the results files have `host.cloud.instance_type` set.

## Testing the time cap (once)
A small run finishes long before any cap, so this needs machines with nothing to do (about $0.65):

    cd infra && npx cdk deploy BenchStack --exclusively -c maxHours=1

Leave them alone. About an hour after they boot, both must reach "terminated" by themselves (the first command under "Is anything still running?" prints nothing). Then `make bench-down` must delete the stack cleanly. If a machine is still running after 75 minutes, the cap doesn't work: run `make bench-down` at once and don't start a long run.

## A full run

    python3 bench/cloud.py run --grid sift1m-full --dataset sift1m

The sweep is stopped 30 minutes before the cap. It prints the highest compute cost and asks you to type `yes`. The default cap is 14 hours; set `--max-hours` from measured unit times (the target is about $10 per session). Results land in `bench/results/` with the instance type in the name. Commit them unedited.

| Exit code | Meaning | What to do |
|---|---|---|
| 0 | both results collected, stack destroyed | commit the files |
| 1 | a run failed or a result is invalid | read `run.log` and `ssm.log` in `bench/work/cloud/<run-id>/<type>/`; exit code 124 in the message means the sweep hit the time cap |
| 2 | a check failed or you declined | nothing was created |
| 3 | drift check flagged | the files are kept but not citable: rerun |
| 4 | lost contact with AWS | `collect` (below) |
| 5 | teardown failed | see "Is anything still running?" |

## int8 and build scaling

    python3 bench/cloud.py run --grid extras --dataset sift1m --max-hours 6

`extras` is not a grid: the machines run `bench/extras.py`. Same collection, teardown, drift check and exit codes. The file is `extras-sift1m-<type>-<date>-<sha>.json`.

## A command ends with `AccessDenied`
It was sent with your `aws login` session. AWS refuses those, whatever the session may do (ADR 0014, amendment 3). `cloud.py` and `check-deployment.sh` use the stack's `OperatorRole` by themselves; `aws ssm send-command` by hand doesn't.

## Reconnecting

    python3 bench/cloud.py collect <run-id>

The run id is printed at the start and names a file in `bench/work/cloud/`. It waits for the machines, downloads, and destroys the stack, but only a stack whose instances are this run's; otherwise it only downloads. It is safe to run again. Uploaded results stay in the bucket for 90 days.

Closing the laptop is safe: each machine terminates itself after uploading, or at the time cap. An empty `BenchStack` then remains until `collect` or `make bench-down`.

## A result that couldn't be uploaded
`cloud.py` says so and leaves the stack up. Until the time cap, rescue the file (needs the Session Manager plugin):

    aws ssm start-session --region us-east-2 --target <instance-id>
    sudo ls /opt/bench/out
    sudo /opt/bench/bin/aws s3 cp /opt/bench/out/<file> s3://<bucket>/results/<run-id>/<type>/<file>

Download it from the bucket, then `make bench-down`. `collect` won't pick it up, because that machine's `status.json` says the run failed to upload.

## Is anything still running?

    aws ec2 describe-instances --region us-east-2 --filters Name=tag:project,Values=Vector-Index \
      Name=instance-state-name,Values=pending,running,stopping,stopped \
      --query 'Reservations[].Instances[].InstanceId' --output text
    aws cloudformation describe-stacks --region us-east-2 --stack-name BenchStack

The first should print nothing and the second should say the stack does not exist. If not: `make bench-down`. If that fails, terminate the instances in the EC2 console, then delete the stack in CloudFormation.

## Removing everything
1. `make bench-down`
2. `cd infra && npx cdk destroy BenchBaseStack`
3. The bucket is kept on purpose. Empty and delete it in the S3 console.
4. The `CDKToolkit` bootstrap stack stays; delete it only if nothing else in the account uses CDK.
