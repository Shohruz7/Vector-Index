# Runbook: the server

Design: [ADR 0015](../adr/0015-wal-snapshots-and-recovery.md) (storage), [ADR 0016](../adr/0016-server-protocol-and-http-library.md) (HTTP), [ADR 0017](../adr/0017-server-deployment.md) (AWS).

## Run it locally
    docker build -t vindex-server .
    docker run --name vindex -p 127.0.0.1:8080:8080 -v vindex:/data \
      -e VINDEX_READ_TOKEN=... -e VINDEX_WRITE_TOKEN=... vindex-server

Each token needs at least 16 characters (`openssl rand -hex 32`). There is no TLS: publish the port on localhost only. Stop it with `docker stop -t 60 vindex`, so that it can finish a running snapshot.

## Restore a collection from a copy
A copy holds the state at its snapshot. Later writes are not in it.

1. Download it **under its own name**: `aws s3 cp s3://<bucket>/<prefix>/<collection>/snapshot-<lsn>.vidx .`
   - Choose by **upload time** (`aws s3 ls`), not by the highest LSN. LSNs start again if a collection is deleted and created anew, or restored from an older copy, so the highest one can be from the old collection.
   - When you reuse a name on purpose, first move the old copies to another prefix.
2. Stop the server. Only one process can use the data directory.
3. Run `VINDEX_DATA=<data directory> vindex-server restore snapshot-<lsn>.vidx <new name>` as the user the server runs as. The name must not exist yet.
4. Start the server, and compare `size` in `GET /collections/<new name>/stats` with what you expect.

## A collection refuses writes (`writes_stopped`)
A write to the disk failed, and the server no longer trusts that log. Searches go on. Find the reason in the server's log or in `stopped` of `/stats`, fix it (usually a full disk), and restart the server. It recovers from its files.

## Deploy it on AWS
A human runs every step that creates or destroys something. It costs about $0.02 per hour, and the machine deletes itself after 24 hours at the latest.

1. **Image.** Push the commit, then run the `release` workflow on that branch (GitHub, Actions, release, Run workflow). The summary of the arm64 `image` job has the image with its digest. The first time, make the package public (GitHub, Packages, vector-index-server, Package settings), because the machine has no GitHub login.
2. **Bucket.** `BenchBaseStack` has to be deployed with the rule for `server/`, and its bucket has to hold `datasets/siftsmall.tar.gz`. The siftsmall trial in [cloud-bench.md](cloud-bench.md) puts it there.
3. **Deploy:**

       cd infra && npx cdk deploy ServerStack --exclusively \
         -c serverImage=ghcr.io/shohruz7/vector-index-server@sha256:<digest> -c serverHours=6

4. **Check:** `infra/scripts/check-deployment.sh | tee deployment.log`. It writes, searches, kills the server five times during writes, takes a snapshot, restores it from S3, reboots the machine and searches again.
5. **Remove `ServerStack`** with the CDK CLI or in the CloudFormation console, the same day. The time cap ends the machine, but not the stack.
6. **Confirm** that no machine is left:

       aws ec2 describe-instances --region us-east-2 --filters Name=tag:project,Values=Vector-Index \
         Name=instance-state-name,Values=pending,running,stopping,stopped \
         --query 'Reservations[].Instances[].InstanceId'

To use the server from your own machine, install AWS's Session Manager plugin and forward the port:

    aws ssm start-session --region us-east-2 --target <InstanceId> \
      --document-name AWS-StartPortForwardingSession --parameters portNumber=8080,localPortNumber=8080
