import {
  CfnOutput,
  CfnParameter,
  Duration,
  RemovalPolicy,
  Stack,
  Validations,
  type StackProps,
} from "aws-cdk-lib";
import { CfnBudget } from "aws-cdk-lib/aws-budgets";
import { PolicyStatement, ServicePrincipal } from "aws-cdk-lib/aws-iam";
import { BlockPublicAccess, Bucket, BucketEncryption } from "aws-cdk-lib/aws-s3";
import { Topic } from "aws-cdk-lib/aws-sns";
import { EmailSubscription } from "aws-cdk-lib/aws-sns-subscriptions";
import type { Construct } from "constructs";

/** What survives a benchmark run: the dataset cache, the results and the budget (ADR 0014). */
export class BenchBaseStack extends Stack {
  readonly bucket: Bucket;

  constructor(scope: Construct, id: string, props?: StackProps) {
    super(scope, id, props);

    this.bucket = new Bucket(this, "Bucket", {
      blockPublicAccess: BlockPublicAccess.BLOCK_ALL,
      encryption: BucketEncryption.S3_MANAGED,
      enforceSSL: true,
      removalPolicy: RemovalPolicy.RETAIN,
      lifecycleRules: [
        // The committed copy in bench/results/ is the record.
        { prefix: "results/", expiration: Duration.days(90) },
        // Snapshots of the deployed server (ADR 0017).
        { prefix: "server/", expiration: Duration.days(7) },
        { abortIncompleteMultipartUploadAfter: Duration.days(1) },
      ],
    });
    Validations.of(this.bucket).acknowledge({
      id: "AwsSolutions-S1",
      reason: "No access logs: one user, public datasets and benchmark results only.",
    });

    // Given at the first deploy, so no address is ever committed.
    const email = new CfnParameter(this, "AlertEmail", {
      type: "String",
      allowedPattern: "[^@\\s]+@[^@\\s]+",
    });

    const topic = new Topic(this, "Alerts", { enforceSSL: true });
    topic.addSubscription(new EmailSubscription(email.valueAsString));
    topic.addToResourcePolicy(
      new PolicyStatement({
        principals: [new ServicePrincipal("budgets.amazonaws.com")],
        actions: ["sns:Publish"],
        resources: [topic.topicArn],
        conditions: { StringEquals: { "aws:SourceAccount": this.account } },
      }),
    );

    const budget = new CfnBudget(this, "Budget", {
      budget: {
        budgetType: "COST",
        timeUnit: "MONTHLY",
        budgetLimit: { amount: 30, unit: "USD" },
        // Reads $0 until the "project" cost allocation tag is activated (see the runbook).
        costFilters: { TagKeyValue: ["user:project$Vector-Index"] },
      },
      notificationsWithSubscribers: [50, 80, 100].map((threshold) => ({
        notification: {
          notificationType: "ACTUAL",
          comparisonOperator: "GREATER_THAN",
          threshold,
          thresholdType: "PERCENTAGE",
        },
        subscribers: [{ subscriptionType: "SNS", address: topic.topicArn }],
      })),
    });
    // Budgets checks that it may publish when the budget is created.
    budget.node.addDependency(topic);

    new CfnOutput(this, "BucketName", { value: this.bucket.bucketName });
  }
}
