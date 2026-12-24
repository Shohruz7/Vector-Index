import assert from "node:assert/strict";
import { test } from "node:test";
import { Template, Match } from "aws-cdk-lib/assertions";
import { Bucket } from "aws-cdk-lib/aws-s3";
import { buildApp } from "../lib/app.ts";

const template = () => Template.fromStack(buildApp().base);

test("the bucket is private, SSL-only, kept, and expires results after 90 days", () => {
  const t = template();
  t.hasResource("AWS::S3::Bucket", {
    DeletionPolicy: "Retain",
    Properties: {
      PublicAccessBlockConfiguration: {
        BlockPublicAcls: true,
        BlockPublicPolicy: true,
        IgnorePublicAcls: true,
        RestrictPublicBuckets: true,
      },
      LifecycleConfiguration: {
        Rules: Match.arrayWith([Match.objectLike({ Prefix: "results/", ExpirationInDays: 90 })]),
      },
    },
  });
  t.hasResourceProperties("AWS::S3::BucketPolicy", {
    PolicyDocument: {
      Statement: Match.arrayWith([
        Match.objectLike({
          Effect: "Deny",
          Condition: { Bool: { "aws:SecureTransport": "false" } },
        }),
      ]),
    },
  });
});

test("the budget is $30 a month on this project, with alerts at 50, 80 and 100%", () => {
  const budgets = Object.values(template().findResources("AWS::Budgets::Budget"));
  assert.equal(budgets.length, 1);
  const { Budget, NotificationsWithSubscribers: alerts } = budgets[0].Properties;
  assert.deepEqual(Budget.BudgetLimit, { Amount: 30, Unit: "USD" });
  assert.equal(Budget.TimeUnit, "MONTHLY");
  assert.deepEqual(Budget.CostFilters, { TagKeyValue: ["user:project$Vector-Index"] });
  assert.deepEqual(
    alerts.map((a: { Notification: { Threshold: number } }) => a.Notification.Threshold),
    [50, 80, 100],
  );
  for (const a of alerts) assert.equal(a.Subscribers[0].SubscriptionType, "SNS");
});

test("budget alerts reach email, and no address or account id is in the template", () => {
  const t = template();
  t.hasResourceProperties("AWS::SNS::Subscription", {
    Protocol: "email",
    Endpoint: { Ref: "AlertEmail" },
  });
  t.hasResourceProperties("AWS::SNS::TopicPolicy", {
    PolicyDocument: {
      Statement: Match.arrayWith([
        Match.objectLike({
          Principal: { Service: "budgets.amazonaws.com" },
          Condition: { StringEquals: { "aws:SourceAccount": { Ref: "AWS::AccountId" } } },
        }),
      ]),
    },
  });
  const text = JSON.stringify(t.toJSON());
  assert.doesNotMatch(text, /\b\d{12}\b/);
  assert.doesNotMatch(text, /@[\w-]+\.\w/);
});

test("the bucket carries both tags", () => {
  template().hasResourceProperties("AWS::S3::Bucket", {
    Tags: [
      { Key: "env", Value: "bench" },
      { Key: "project", Value: "Vector-Index" },
    ],
  });
});

test("cdk-nag runs on the app: an unsafe bucket fails synth", () => {
  const { app, base } = buildApp();
  new Bucket(base, "Unsafe");
  assert.throws(() => app.synth(), /Validation failed/);
});

test("template snapshot", (t) => {
  t.assert.snapshot(template().toJSON());
});
