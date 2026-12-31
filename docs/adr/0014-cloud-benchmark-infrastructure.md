# 0014. Cloud benchmark infrastructure: two stacks, machines that remove themselves

Status: accepted
Date: 2026-12-23 (accepted 2026-12-23)

## Context
M12 runs `bench/sweep.py` on a c7i.2xlarge and a c7g.2xlarge. ADR 0010 already fixes how the measuring is done (one instance, one session, pinned, headless, results through S3). This ADR decides what surrounds it: where data lives, how machines are stopped, and what they run.

Constraints:
- **Sessions are long.** The full grid took 7.4 h on the Mac (`bench/results/sweep-sift1m-sift1m-full-20261210-bb0dddc.json`). EC2 speed is unknown.
- **The operator is one person with a laptop** that sleeps, loses Wi-Fi and gets closed.
- **Money.** The human set a target of about $10 per full session on 2026-12-23, replacing SPEC §8.1's $3. The two machines cost about $0.65/h together in us-east-1 (third-party price pages, to be checked on AWS before the first run).
- **Budget alerts are slow.** AWS updates budget data up to three times a day, typically 8 to 12 hours apart ([AWS docs](https://docs.aws.amazon.com/cost-management/latest/userguide/budgets-best-practices.html)). They report a mistake; they can't stop one.
- **A session can't move to a new machine.** A machine that dies takes its unfinished session with it.

## Options
The main choice is what survives a run and who is responsible for stopping the machines.

1. **One ephemeral stack; the runner destroys it** (SPEC §8.1 as written).
   - Pros: one stack; after teardown nothing is left.
   - Cons: teardown deletes the dataset cache, any results not yet downloaded, and the budget before its data arrives. If the laptop sleeps, both machines keep running.
   - Cost to switch later: low, but the first lost session costs a day and about $5 to $6 (estimate).
2. **Two stacks; machines also remove themselves.** A small permanent stack holds the bucket and budget. An ephemeral one holds the network and machines. Each machine terminates after uploading, or when a time cap runs out.
   - Pros: results are safe before anything is deleted; the highest possible compute cost is known before the run; the laptop may disappear at any point.
   - Cons: a second stack to deploy once; storage costs cents per month; a machine that ends early can't be inspected.
   - Cost to switch later: low.
3. **AWS Batch, or Step Functions around EC2.**
   - Pros: AWS handles timeouts and retries; no runner has to stay connected.
   - Cons: more services, permissions and concepts for two machines run a few times. Batch adds containers and placement choices between us and the hardware we want to measure.
   - Cost to switch later: medium.
4. **No CDK: a script that calls `aws ec2 run-instances`.**
   - Pros: least code.
   - Cons: we'd have to track and delete every resource ourselves, which is where forgotten costs come from. CONVENTIONS requires CDK and `cdk-nag`.
   - Cost to switch later: medium.

## Decision
**Option 2**, accepted by the human on 2026-12-23. A run lasts longer than anyone will watch it, so safety can't depend on the laptop, and results must outlive the machines.

**Stacks** (region us-east-2, see amendment 2)
- `BenchBaseStack`, kept: the bucket and the budget.
  - The bucket is private and has the prefixes `datasets/` and `results/`. Raw results and logs expire after 90 days, because the committed copy is the record.
  - The budget is $30 per month for the project, with alerts at 50, 80 and 100% through one SNS topic to email. That is room for two full sessions and some small ones.
- `BenchStack`, ephemeral: the network, both machines, their role and the `run-bench` SSM document. `cloud.py` creates it and destroys it.
- The role can read `datasets/`, write `results/` and talk to SSM. It can't delete anything or read other results.

**Stopping the machines: three layers**
1. **After the upload**, successful or not, the machine shuts down a few minutes later, so SSM can still report the outcome. The shutdown behaviour is set to terminate.
2. **A time cap of 14 hours from boot**, set in user data before anything else runs. At $0.65/h for the pair, that is at most about $9 of compute.
3. **`cloud.py` destroys the stack** on success, failure and Ctrl-C.

The first two work with the laptop off. The cap is a deploy setting; M12b adjusts it from measured unit times.

**On the machine**
- **Ubuntu 24.04**, on x86 and ARM, because CI already builds and tests there. The current AMI is looked up at deploy time, and its id is recorded in the results (ADR 0010).
- **clang for both vindex and hnswlib**, set explicitly. The two would otherwise use whatever each build tool finds first. FAISS comes as a prebuilt wheel, as it did in M3.
- **Clone, build and sweep all run as the `ubuntu` user**, not root, so git trusts the repo and `git_dirty` is a real answer.
- **Datasets come only from the bucket** and are checked against `scripts/checksums.txt` in strict mode.

**Network**
- No inbound rules. Access is through SSM only.
- Outbound: ports 443 and 80. Port 80 is for Ubuntu's default package mirrors; apt checks signatures on what it downloads. S3 traffic uses the free gateway endpoint.

**Permissions for people and agents**
- The human runs `cloud.py`. Agents are denied `cdk destroy`, and `cloud.py` calls it.
- Nothing deploys from CI, so there is no AWS role for GitHub.

M12a also updates SPEC §8.1: two stacks, and about $10 per full session.

## Amendments
1. **Safety rules found while building and reviewing M12a** (2026-12-23, accepted under the human's standing approval to take the recommended option).
   - **One exception to "destroy on failure":** a machine that holds the only copy of a result (it could not upload it) is left up until the time cap, and the runner leaves the stack. The same when the runner loses contact with AWS after starting a run.
   - **`collect` destroys a stack only when its instance ids match the run's.** Otherwise it only downloads.
   - **The sweep stops 30 minutes before the cap**, so the logs are uploaded by a machine that is still up.
   - **The cap is re-armed on every boot**, because a scheduled `shutdown` is lost on reboot.
2. **Region us-east-2 instead of us-east-1** (2026-12-26, approved by the human). The account's organization denies EC2, CloudFormation and SSM in us-east-1, and the vCPU quota there is 5. In us-east-2 they are allowed, the quota is 16, all three zones offer both machine types, and the prices are the same or lower. Nothing had been deployed. Another project of the human uses the same region and quota, so check what is running before each session.
3. **Commands are sent as a role in the stack, not with the login itself** (2026-12-30, under the human's full permission for the AWS runs).
   - The first trial run failed on both machines: SSM accepted each command, then marked it `AccessDenied` before it reached the machine. The sender was an `aws login` session of an administrator role. Two other projects of the human saw the same, and there the same command worked when a role sent it. Why AWS does this is not known.
   - `BenchStack` and `ServerStack` each have an `OperatorRole`. It may send only the stack's own document, only to the stack's machines, and read the output. `cloud.py` and `check-deployment.sh` use it through a private copy of the AWS config; the AWS CLI still handles all keys. The role is deleted with the stack.
   - Any identity in the account that may assume roles can use it while the stack exists.

## Consequences
- Easier:
  - closing the laptop is safe, and `cloud.py` can reconnect or just collect the results later;
  - the highest compute cost is printed before each run;
  - the machine that finishes first stops costing money first.
- Harder:
  - a failed run can only be studied through its uploaded logs, so the upload must also happen on failure;
  - a cap that is too short throws away a nearly finished session;
  - after the machines are gone, the empty `BenchStack` can remain until `cloud.py` or the human destroys it. An empty VPC has no hourly charge, but it should not be left lying around;
  - `BenchBaseStack` has to be removed by hand at the end of the project.
- To verify in M12b, on the first siftsmall run:
  - deleting the stack works when its instances have already terminated themselves;
  - the time cap really terminates a machine.
  - **Both verified on 2026-12-30:** two idle machines with a 1-hour cap terminated themselves, and the stack deleted cleanly, then and after every run.
- Revisit if:
  - measured sessions come close to 14 hours, or cost more than $10;
  - drift checks fail often (ADR 0010 then moves to a dedicated host or `.metal`, which changes the cost);
  - M11 needs a server stack, which should be separate from both of these.

## Interview angle
- **Q: How do you make sure a benchmark fleet can't run up a bill?**
  A: The machines stop themselves. Each one terminates after uploading its results, and a time cap set at boot ends it whatever else happens. The runner's teardown and the budget alerts come on top, because a laptop can sleep and AWS budget data can be half a day old.
- **Q: Why two stacks instead of one?**
  A: They have different lifetimes. The machines should disappear after every run, while the dataset cache, the results and the budget must survive it. In one stack, every teardown would risk deleting results we hadn't downloaded yet.
- **Q: Why not AWS Batch?**
  A: Batch is good at running many jobs on whatever capacity fits. This is two long jobs on two exact machine types, where the hardware is what we measure. A small stack and a script are easier to explain, and there is less between the benchmark and the CPU.
