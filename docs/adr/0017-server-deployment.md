# 0017. Deploying and measuring the server on AWS

Status: accepted
Date: 2026-12-26

## Context
SPEC §8.2 describes an optional demo: one t4g.small with the server's container, a volume for the data, and copies in S3. The human wants the server deployed and measured on AWS, once, together with the M12b sessions, and everything destroyed afterwards.

Two different questions are involved:
- **How fast is it?** This needs machines with steady speed. A t4g.small has burstable CPU and 2 GB of memory, too little for SIFT1M (its f32 rows alone are 512 MB, and a compaction needs a second copy).
- **Does it work as a deployment?** Real permissions, a real multipart upload and restore, a restart, and a disk that is lost. This needs no fast machine.

Constraints: region us-east-2 with 16 vCPUs, shared with another project (ADR 0014, amendment 2); SSM-only access and no inbound traffic (CONVENTIONS); no TLS in the server (ADR 0016); a cost of about $10 to $14 for all sessions.

## Options
1. **Measure on `BenchStack`, deploy on a small `ServerStack`.** `bench/server.py` runs like `bench/extras.py`: another job for `cloud.py`, on both machines.
   - Pros: no new code for the measurement; the same checks, time cap, teardown and drift rules; results for x86 and ARM; the deployment stays as cheap as SPEC planned.
   - Cons: the numbers don't come from the deployed machine, which has to be said wherever both appear.
   - Cost to switch later: low.
2. **One large `ServerStack` for both** (c7g.2xlarge).
   - Pros: the measured server is the deployed one.
   - Cons: a second copy of the machinery for commands, results, time caps and teardown; ARM only; about $0.30 per hour while it is only a demo.
3. **ECS Fargate** behind a load balancer.
   - Pros: no machine to manage; TLS at the load balancer.
   - Cons: a load balancer and a certificate for a demo of a few hours; storage that survives a task needs EFS, whose `fsync` is slower, and the write-ahead log depends on it.

## Decision
**Option 1.**

### Measurement
- `cloud.py run --grid server --dataset sift1m` runs `bench/server.py` on the c7i.2xlarge and the c7g.2xlarge, after a cheap run with siftsmall.
- **Server and clients share the machine,** on separate cores: 6 for the server, 2 for the 64 clients. The network is therefore not part of the times. The results file records this.
- The server runs directly, not in a container.

### Deployment: `ServerStack`
- **One t4g.small** (Ubuntu 24.04, arm64), in its own VPC: one public subnet, no NAT, an S3 gateway endpoint, **no inbound rule**. Clients come through an SSM port forward, which is encrypted and needs AWS credentials.
- **Image:** built and tested by GitHub Actions for a pushed commit, and stored in GitHub's registry. The stack takes the image by its digest, so what runs is what was tested. Building on the machine isn't possible with 2 GB.
- **Data** on a separate encrypted gp3 volume of 20 GB, mounted at `/data`.
- **Tokens** are made on the machine at first boot, in a file only root can read. They are never in the template, in user data or in a log.
- **Copies** go to `server/` in the existing bucket. The role may read and write there and nowhere else. They expire after 7 days (SPEC: keep 7 copies; a rule by age is simpler).
- systemd starts the container again after a crash or a reboot.
- **It terminates itself after 24 hours** at the latest, like the benchmark machines.
- **Changed from SPEC §8.2:** no CloudWatch alarms on disk, memory and 5xx. They need an agent and matter for a server that stays up, not for one that lives hours. `/metrics` has the same information.

### What the deployment has to show
A script checks these in order, and its output is kept:
1. Create a collection, write siftsmall, and search with recall checked against the ground truth.
2. Kill the container during writes; no acknowledged write is lost.
3. Reboot the machine; the data is there.
4. Take a snapshot; it arrives in S3.
5. Restore it under a new name; searches give the same results.

### Who runs it
Every command that creates or destroys something in AWS is run by the human, after the expected cost was stated.

## Consequences
- Easier: one runner for all measurements; the deployment costs about $0.02 per hour.
- Harder: the image has to be pushed to a registry before the deployment, so the branch must be pushed first.
- Not shown: speed on the deployed machine, speed over a real network, and power loss.
- Revisit if: the server should stay up. Then it needs TLS, alarms, updates, and a machine that fits its data.

## Interview angle
- **Q: Why didn't you benchmark the deployed server?**
  A: Its CPU is burstable, so its speed depends on how busy it was before. I measured on the same fixed-performance machines as the library, and used the deployment to test what only a deployment can: permissions, uploads, reboots and recovery.
- **Q: The server has no TLS. How is it safe to deploy?**
  A: It has no inbound rule at all. Clients reach it through an SSM port forward, which is encrypted and tied to AWS credentials. A public service would need a proxy with TLS in front.
