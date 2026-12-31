# AWS: checks, costs and what was done

A log of everything done on AWS for M11b and M12b. No account ids here.

## Checks before the deployment (2026-12-26, read-only, no cost)

| Check | us-east-1 | us-east-2 |
|---|---|---|
| Allowed by the organization's service control policy | **No:** EC2, CloudFormation and SSM are denied | yes |
| On-demand vCPU quota (16 needed) | 5 | 16 |
| c7i.2xlarge, on-demand (AWS price list) | $0.357/h | $0.357/h |
| c7g.2xlarge, on-demand (AWS price list) | $0.290/h | $0.289/h |

- The account belongs to an AWS organization, whose policy decides which regions can be used. `us-west-2` is denied as well.
- **`infra/` and `bench/cloud.py` are set to us-east-1,** so a deployment would have failed. **Moved to us-east-2** with the human's approval (ADR 0014, amendment 2).
- The cost allocation tag can't be read from this account. The `project` tag may have to be activated by the organization's owner, and **until then the $30 budget reads $0**. The time limits on the machines don't depend on it.
- us-east-2 already has three CloudFormation stacks: `CDKToolkit`, and two of another project (`H2ProxyStack`, `H2ProxyRegistryStack`), created the same day. Don't touch them. **That project shares the 16 vCPU quota, and our two benchmark machines need all 16,** so check what is running before each session.

## Expected cost
Both benchmark machines together cost about $0.67 per hour, with disks and public IP addresses.

| Part | Machines | Likely | At most |
|---|---|---|---|
| Small trial run | both | $0.35 | $1.35 (2 h limit) |
| Check that the machines shut themselves down | both | $0.65 | $0.65 |
| Full SIFT1M comparison | both | $5 to $7.50 | $9.30 (14 h limit) |
| Ablation | both | $1 to $1.70 | $2.65 (4 h limit) |
| int8 and build scaling | both | $1.35 to $2.65 | $4 (6 h limit) |
| Server benchmark (ADR 0017) | both | $1.35 | $2.70 (4 h limit) |
| Deployed server, S3 upload and restore (ADR 0017) | t4g.small | $0.10 | $0.60 (24 h limit) |
| **Total** | | **$10 to $14** | **about $21** |

The likely times are guesses, partly from the Mac sessions. A session that fails its drift check has to be repeated, which costs extra.

## Order, cheapest first
Each step must pass before the next one starts:
1. Everything works locally: tests, containers, a fake `aws`.
2. The small trial run and the shutdown check.
3. The server: siftsmall first, then the benchmark, a real upload and restore.
4. The long benchmark sessions.
5. Destroy the temporary stacks, and check that nothing is left running.

## Log
All in us-east-2. The human gave full permission for these runs on 2026-12-30, and an agent ran them.

| When (UTC) | What | Result |
|---|---|---|
| 2026-12-30 | `BenchBaseStack` from commit `ac34693` | Deployed; the alert address is confirmed |
| 2026-12-30 13:45 | siftsmall trial, run `20261230-134503-ac34693` | **Failed**, no results: SSM refused both commands with `AccessDenied`. Fixed with a role in the stack (ADR 0014, amendment 3). Both machines terminated and `BenchStack` was deleted without help |
| 2026-12-30 14:14 | siftsmall trial again, commit `814b154` | Valid files from both machines. c7i flagged for drift: only FAISS moved (12.6%), the others less than 0.6%. Not for quoting |
| 2026-12-30 16:37 | Idle machines with a 1-hour limit | Both terminated themselves by 17:38 (`InstanceInitiatedShutdown`) |
| 2026-12-30 | Server benchmark, siftsmall and then SIFT1M | Both pass on both machines, drift within the limit; [results](results.md) |
| 2026-12-30 | `ServerStack`, first try | Failed before creating anything: CDK found no credentials. An `aws login` token lasts 15 minutes; the AWS CLI renews it, and CDK seems not to. Any AWS CLI call right before CDK helps |
| 2026-12-30 19:36 | `ServerStack` and its checks | All pass; the stack was deleted afterwards |
| 2026-12-30 19:43 | Ablation, first try | Never started: another `cdk` command was still running in the same folder. Nothing was created |
| 2026-12-30 | Ablation, 4-hour limit, commit `814b154` | Stopped by the agent after about 40 minutes: the limit was too short for c7g |
| 2026-12-30 | Ablation, 7-hour limit, commit `814b154` | Citable on both machines |
| 2026-12-31 | int8 and build scaling, commit `2dd1e65` | Passed on both |
| 2026-12-31 05:56 | Full SIFT1M comparison, 20-hour limit, commit `2dd1e65` | Both flagged for drift; `BenchStack` deleted. Not rerun |
