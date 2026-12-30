import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { readFileSync } from "node:fs";
import { test } from "node:test";
import { Match, Template } from "aws-cdk-lib/assertions";
import { buildApp } from "../lib/app.ts";

const template = (context?: Record<string, unknown>) =>
  Template.fromStack(buildApp({ context }).bench);
/* eslint-disable @typescript-eslint/no-explicit-any -- synthesised CloudFormation is untyped */
const resources = (t: Template, type: string): any[] => Object.values(t.findResources(type));
const document = (t: Template) => resources(t, "AWS::SSM::Document")[0].Properties.Content;
const script = readFileSync(new URL("../scripts/run-bench.sh", import.meta.url), "utf8");

test("exactly the two machines, with no NAT gateway and no SSH key", () => {
  const t = template();
  const instances = resources(t, "AWS::EC2::Instance");
  assert.deepEqual(instances.map((i) => i.Properties.InstanceType).sort(), [
    "c7g.2xlarge",
    "c7i.2xlarge",
  ]);
  for (const i of instances) assert.equal(i.Properties.KeyName, undefined);
  t.resourceCountIs("AWS::EC2::NatGateway", 0);
  t.resourceCountIs("AWS::EC2::VPCEndpoint", 1);
});

test("nothing can connect in, and only 443 and 80 go out", () => {
  const t = template();
  t.resourceCountIs("AWS::EC2::SecurityGroupIngress", 0);
  const groups = resources(t, "AWS::EC2::SecurityGroup");
  assert.equal(groups.length, 1);
  assert.equal(groups[0].Properties.SecurityGroupIngress, undefined);
  assert.deepEqual(
    groups[0].Properties.SecurityGroupEgress.map((r: any) => [r.IpProtocol, r.FromPort, r.ToPort]),
    [
      ["tcp", 443, 443],
      ["tcp", 80, 80],
    ],
  );
});

test("IMDSv2 is required, disks are encrypted and shutting down terminates", () => {
  for (const i of resources(template(), "AWS::EC2::Instance")) {
    assert.equal(i.Properties.MetadataOptions.HttpTokens, "required");
    assert.equal(i.Properties.InstanceInitiatedShutdownBehavior, "terminate");
    assert.equal(i.Properties.PropagateTagsToVolumeOnCreation, true);
    const disk = i.Properties.BlockDeviceMappings[0].Ebs;
    assert.equal(disk.Encrypted, true);
    assert.equal(disk.VolumeSize, 40);
  }
});

test("user data only sets the time cap, first thing and again after a reboot", () => {
  for (const [context, hours] of [
    [undefined, 14],
    [{ maxHours: "2" }, 2],
  ] as const) {
    const t = template(context);
    for (const i of resources(t, "AWS::EC2::Instance")) {
      const userData: string = i.Properties.UserData["Fn::Base64"];
      assert.ok(userData.startsWith(`#!/bin/bash\nshutdown -P +${hours * 60}\n`));
      assert.ok(userData.includes(`+ ${hours * 3600} )) > /var/lib/bench-deadline`));
      assert.ok(userData.includes("/var/lib/cloud/scripts/per-boot/"));
    }
    assert.ok(JSON.stringify(document(t)).includes(`MAX_HOURS=${hours} `));
  }
});

test("after a reboot the machine shuts down at the original deadline", () => {
  const userData: string = resources(template(), "AWS::EC2::Instance")[0].Properties.UserData[
    "Fn::Base64"
  ];
  const script = userData.split("<<'EOF'\n")[1].split("\nEOF")[0];
  for (const [secondsLeft, expected] of [
    [3600, "-P +60"],
    [-10, "-P +0"],
  ] as const) {
    const run = script
      .replace("$(cat /var/lib/bench-deadline)", `$(( $(date +%s) + ${secondsLeft} ))`)
      .replace("shutdown", "echo");
    assert.equal(execFileSync("sh", ["-c", run], { encoding: "utf8" }).trim(), expected);
  }
});

test("the time cap must be 1 to 47 hours", () => {
  for (const maxHours of ["0", "48", "1.5", "soon"]) {
    assert.throws(() => buildApp({ context: { maxHours } }), /maxHours/);
  }
});

test("the role reads datasets/, writes results/ and has no other S3 access", () => {
  const t = template();
  const statements = resources(t, "AWS::IAM::Policy")
    .flatMap((p) => p.Properties.PolicyDocument.Statement)
    .filter((s) => !JSON.stringify(s.Action).includes("ssm:"));
  assert.deepEqual(
    statements.map((s) => s.Action),
    ["s3:GetObject", "s3:PutObject"],
  );
  assert.match(JSON.stringify(statements[0].Resource), /\/datasets\/\*"/);
  assert.match(JSON.stringify(statements[1].Resource), /\/results\/\*"/);
  t.hasResourceProperties("AWS::IAM::Role", {
    ManagedPolicyArns: [
      Match.objectLike({
        "Fn::Join": Match.arrayWith([
          Match.arrayWith([":iam::aws:policy/AmazonSSMManagedInstanceCore"]),
        ]),
      }),
    ],
  });
});

test("commands are sent as a role that can send only run-bench, only to these machines", () => {
  const t = template();
  const send = resources(t, "AWS::IAM::Policy")
    .flatMap((p) => p.Properties.PolicyDocument.Statement)
    .find((s) => s.Action === "ssm:SendCommand");
  const allowed = JSON.stringify(send.Resource);
  assert.equal(send.Resource.length, 3);
  assert.match(allowed, /:document\/.*RunBench/);
  assert.equal(allowed.match(/:instance\//g)?.length, 2);
  assert.doesNotMatch(allowed, /\*/);
  t.hasOutput("OperatorRoleArn", {});
});

test("run-bench accepts only safe values and outlasts the time cap", () => {
  const doc = document(template());
  const pattern = (name: string) => new RegExp(doc.parameters[name].allowedPattern);
  assert.match("a".repeat(40), pattern("commit"));
  for (const bad of ["a".repeat(39), "main", `${"a".repeat(40)}'`]) {
    assert.doesNotMatch(bad, pattern("commit"));
  }
  assert.deepEqual(doc.parameters.dataset.allowedValues, ["siftsmall", "sift1m"]);
  assert.match("sift1m-full", pattern("grid"));
  for (const bad of ["../x", "a'b", "a b", ""]) assert.doesNotMatch(bad, pattern("grid"));
  for (const bad of ["a/b", "a'b", ""]) assert.doesNotMatch(bad, pattern("runId"));
  assert.ok(Number(doc.mainSteps[0].inputs.timeoutSeconds) > 14 * 3600);
});

test("run-bench carries the whole script and stays under the SSM size limit", () => {
  const doc = document(template());
  assert.ok(doc.mainSteps[0].inputs.runCommand.includes(script));
  assert.ok(!script.includes("{{"), "SSM would read double braces as its own parameters");
  assert.ok(!script.includes("\nRUN_BENCH_EOF"), "would end the heredoc early");
  assert.ok(Buffer.byteLength(JSON.stringify(doc)) < 64 * 1024);
});

test("tags, outputs, and no address or account id", () => {
  const t = template();
  const tags = [
    { Key: "env", Value: "bench" },
    { Key: "project", Value: "Vector-Index" },
  ];
  for (const type of ["AWS::EC2::Instance", "AWS::EC2::VPC", "AWS::IAM::Role"]) {
    for (const r of resources(t, type)) {
      for (const tag of tags) {
        assert.ok(
          r.Properties.Tags.some((x: any) => x.Key === tag.Key && x.Value === tag.Value),
          `${type} has no ${tag.Key} tag`,
        );
      }
    }
  }
  t.hasOutput("X86InstanceId", {});
  t.hasOutput("ArmInstanceId", {});
  t.hasOutput("DocumentName", {});
  const text = JSON.stringify(t.toJSON());
  assert.doesNotMatch(text, /\b\d{12}\b/);
  assert.doesNotMatch(text, /[\w.]+@[\w-]+\.\w/);
});

test("template snapshot", (t) => {
  t.assert.snapshot(template().toJSON());
});
