import { CfnOutput, Stack, Validations } from "aws-cdk-lib";
import type { IInstance } from "aws-cdk-lib/aws-ec2";
import { AccountRootPrincipal, PolicyStatement, Role } from "aws-cdk-lib/aws-iam";
import type { CfnDocument } from "aws-cdk-lib/aws-ssm";

/** The role that sends the stack's one command to its machines and reads the output. AWS refuses
 * commands sent with an `aws login` session itself (ADR 0014, amendment 3). */
export function operatorRole(stack: Stack, document: CfnDocument, instances: IInstance[]): void {
  const role = new Role(stack, "OperatorRole", { assumedBy: new AccountRootPrincipal() });
  role.addToPolicy(
    new PolicyStatement({
      actions: ["ssm:SendCommand"],
      resources: [
        stack.formatArn({ service: "ssm", resource: "document", resourceName: document.ref }),
        ...instances.map((i) =>
          stack.formatArn({ service: "ec2", resource: "instance", resourceName: i.instanceId }),
        ),
      ],
    }),
  );
  role.addToPolicy(
    new PolicyStatement({
      actions: ["ssm:DescribeInstanceInformation", "ssm:GetCommandInvocation"],
      resources: ["*"],
    }),
  );
  Validations.of(role).acknowledge({
    id: "AwsSolutions-IAM5",
    reason: "These two read-only SSM actions can't be limited to a resource.",
  });
  new CfnOutput(stack, "OperatorRoleArn", { value: role.roleArn });
}
