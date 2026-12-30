import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { test } from "node:test";
import { Match, Template } from "aws-cdk-lib/assertions";
import { buildApp } from "../lib/app.ts";

const serverImage = `ghcr.io/shohruz7/vector-index-server@sha256:${"a".repeat(64)}`;
const build = (context?: Record<string, unknown>) =>
  buildApp({ context: { serverImage, ...context } });
const template = (context?: Record<string, unknown>) => Template.fromStack(build(context).server!);
/* eslint-disable @typescript-eslint/no-explicit-any -- synthesised CloudFormation is untyped */
const resources = (t: Template, type: string): any[] => Object.values(t.findResources(type));
/** User data, with a name in place of each reference. */
const userData = (t: Template): string => {
  const [, parts] = resources(t, "AWS::EC2::Instance")[0].Properties.UserData["Fn::Base64"][
    "Fn::Join"
  ];
  return parts.map((p: unknown) => (typeof p === "string" ? p : "reference")).join("");
};

test("without an image there is no server stack", () => {
  assert.equal(buildApp().server, undefined);
});

test("one t4g.small that nothing can connect to", () => {
  const t = template();
  const [instance, ...others] = resources(t, "AWS::EC2::Instance");
  assert.equal(others.length, 0);
  assert.equal(instance.Properties.InstanceType, "t4g.small");
  assert.equal(instance.Properties.KeyName, undefined);
  assert.equal(instance.Properties.InstanceInitiatedShutdownBehavior, "terminate");
  t.resourceCountIs("AWS::EC2::SecurityGroupIngress", 0);
  t.resourceCountIs("AWS::EC2::NatGateway", 0);
  const [group] = resources(t, "AWS::EC2::SecurityGroup");
  assert.equal(group.Properties.SecurityGroupIngress, undefined);
  const ports = group.Properties.SecurityGroupEgress.map((e: any) => e.ToPort);
  assert.deepEqual(ports.sort(), [443, 80]);
});

test("both volumes are encrypted and end with the machine", () => {
  const [instance] = resources(template(), "AWS::EC2::Instance");
  const volumes = instance.Properties.BlockDeviceMappings.map((m: any) => m.Ebs);
  assert.equal(volumes.length, 2);
  for (const v of volumes) {
    assert.equal(v.Encrypted, true);
    assert.notEqual(v.DeleteOnTermination, false);
  }
});

test("the role reaches server/ and one dataset only", () => {
  const statements = resources(template(), "AWS::IAM::Policy")
    .flatMap((p) => p.Properties.PolicyDocument.Statement)
    .filter((s) => !JSON.stringify(s.Action).includes("ssm:"));
  assert.equal(statements.length, 2);
  const [copies, dataset] = statements;
  assert.deepEqual(copies.Action, ["s3:GetObject", "s3:PutObject", "s3:AbortMultipartUpload"]);
  assert.match(JSON.stringify(copies.Resource), /\/server\/\*/);
  assert.equal(dataset.Action, "s3:GetObject");
  assert.match(JSON.stringify(dataset.Resource), /\/datasets\/siftsmall\.tar\.gz/);
});

test("the time cap comes first, and no token is in the template", () => {
  const t = template({ serverHours: 3 });
  const lines = userData(t).split("\n");
  assert.equal(lines[1], "shutdown -P +180");
  assert.match(userData(t), /VINDEX_WRITE_TOKEN=\$\(openssl rand -hex 32\)/);
  assert.doesNotMatch(JSON.stringify(t.toJSON()), /TOKEN=[0-9a-f]{16}/);
});

test("the scripts are valid, and SSM sees no parameters in them", () => {
  const t = template();
  execFileSync("bash", ["-n"], { input: userData(t) });
  const [document] = resources(t, "AWS::SSM::Document");
  const text = JSON.stringify(document.Properties.Content);
  assert.deepEqual(text.match(/\{\{.*?\}\}/g), ["{{ phase }}"]);
});

test("a tag, another registry or too many hours are refused", () => {
  for (const image of [
    "ghcr.io/a/b:latest",
    `docker.io/a@sha256:${"a".repeat(64)}`,
    "x'; reboot",
  ]) {
    assert.throws(() => build({ serverImage: image }), /serverImage/);
  }
  assert.throws(() => build({ serverHours: 25 }), /serverHours/);
});

test("cdk-nag accepts the stack", () => {
  build().app.synth();
});

test("the bucket drops the server's copies after 7 days", () => {
  Template.fromStack(build().base).hasResourceProperties("AWS::S3::Bucket", {
    LifecycleConfiguration: {
      Rules: Match.arrayWith([Match.objectLike({ Prefix: "server/", ExpirationInDays: 7 })]),
    },
  });
});

test("template snapshot", (t) => {
  t.assert.snapshot(template().toJSON());
});
