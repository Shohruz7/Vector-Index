import { App, Tags, Validations, type AppProps } from "aws-cdk-lib";
import { AwsSolutionsChecks } from "cdk-nag";
import { BenchBaseStack } from "./bench-base-stack.ts";
import { BenchStack } from "./bench-stack.ts";

/** The whole CDK app, shared by bin/app.ts and the tests. */
export function buildApp(props?: AppProps) {
  const app = new App({
    ...props,
    context: {
      // The bucket cannot be removed from the base stack while the machines still refer to it.
      "@aws-cdk/core:defaultCrossStackReferences": "strong",
      ...props?.context,
    },
  });
  // No account: synth works without credentials, and no account id can reach a file.
  const env = { region: "us-east-1" };

  const base = new BenchBaseStack(app, "BenchBaseStack", { env });
  const bench = new BenchStack(app, "BenchStack", {
    env,
    bucket: base.bucket,
    az: app.node.tryGetContext("az") ?? "us-east-1a",
    maxHours: Number(app.node.tryGetContext("maxHours") ?? 14),
  });

  Tags.of(app).add("project", "Vector-Index");
  Tags.of(app).add("env", "bench");
  Validations.of(app).addPlugins(new AwsSolutionsChecks(app));
  return { app, base, bench };
}
