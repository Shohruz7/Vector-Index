import { readFileSync } from "node:fs";
import { CfnOutput, Stack, Validations, type StackProps } from "aws-cdk-lib";
import * as ec2 from "aws-cdk-lib/aws-ec2";
import { ManagedPolicy, PolicyStatement, Role, ServicePrincipal } from "aws-cdk-lib/aws-iam";
import type { IBucket } from "aws-cdk-lib/aws-s3";
import { CfnDocument } from "aws-cdk-lib/aws-ssm";
import type { Construct } from "constructs";
import { timeCap } from "./bench-stack.ts";
import { closedNetwork } from "./closed-network.ts";
import { operatorRole } from "./operator-role.ts";

const read = (name: string) => readFileSync(new URL(`../scripts/${name}`, import.meta.url), "utf8");
const DIGEST = /^ghcr\.io\/[a-z0-9._/-]+@sha256:[0-9a-f]{64}$/;

export interface ServerStackProps extends StackProps {
  bucket: IBucket;
  az: string;
  /** Hours after boot at which the machine terminates, whatever it is doing. */
  maxHours: number;
  /** By digest, so that what runs is what CI tested. */
  image: string;
}

/** The deployed server: one small machine without inbound traffic (ADR 0017). */
export class ServerStack extends Stack {
  constructor(scope: Construct, id: string, props: ServerStackProps) {
    super(scope, id, props);
    const { bucket, az, maxHours, image } = props;
    if (!DIGEST.test(image)) {
      throw new Error(`serverImage must be ghcr.io/<name>@sha256:<digest>, got ${image}`);
    }
    if (!Number.isInteger(maxHours) || maxHours < 1 || maxHours > 24) {
      throw new Error(`serverHours must be a whole number from 1 to 24, got ${maxHours}`);
    }

    const { vpc, securityGroup } = closedNetwork(this, az, "vindex-server");
    const role = new Role(this, "Role", {
      assumedBy: new ServicePrincipal("ec2.amazonaws.com"),
      managedPolicies: [ManagedPolicy.fromAwsManagedPolicyName("AmazonSSMManagedInstanceCore")],
    });
    role.addToPolicy(
      new PolicyStatement({
        actions: ["s3:GetObject", "s3:PutObject", "s3:AbortMultipartUpload"],
        resources: [bucket.arnForObjects("server/*")],
      }),
    );
    role.addToPolicy(
      new PolicyStatement({
        actions: ["s3:GetObject"],
        resources: [bucket.arnForObjects("datasets/siftsmall.tar.gz")],
      }),
    );
    Validations.of(role).acknowledge(
      {
        id: "AwsSolutions-IAM4",
        reason: "AmazonSSMManagedInstanceCore is AWS's policy for SSM-only access.",
      },
      {
        id: "AwsSolutions-IAM5",
        reason: "Object wildcard under server/ only: snapshot names are not known ahead.",
      },
    );

    const userData = ec2.UserData.forLinux();
    userData.addCommands(
      // First, so the machine ends even if nothing else ever runs on it.
      ...timeCap(maxHours),
      `export IMAGE='${image}' BUCKET='${bucket.bucketName}' REGION='${this.region}'`,
      read("setup-server.sh"),
    );
    const disk = (size: number) =>
      ec2.BlockDeviceVolume.ebs(size, {
        encrypted: true,
        volumeType: ec2.EbsDeviceVolumeType.GP3,
      });
    const instance = new ec2.Instance(this, "Server", {
      vpc,
      vpcSubnets: { subnetType: ec2.SubnetType.PUBLIC },
      instanceType: new ec2.InstanceType("t4g.small"),
      machineImage: ec2.MachineImage.fromSsmParameter(
        "/aws/service/canonical/ubuntu/server/24.04/stable/current/arm64/hvm/ebs-gp3/ami-id",
        { os: ec2.OperatingSystemType.LINUX },
      ),
      securityGroup,
      role,
      userData,
      associatePublicIpAddress: true,
      httpTokens: ec2.HttpTokens.REQUIRED,
      instanceInitiatedShutdownBehavior: ec2.InstanceInitiatedShutdownBehavior.TERMINATE,
      propagateTagsToVolumeOnCreation: true,
      // Both volumes are deleted with the machine; the copies in S3 stay for 7 days.
      blockDevices: [
        { deviceName: "/dev/sda1", volume: disk(12) },
        { deviceName: "/dev/sdf", volume: disk(20) },
      ],
    });
    Validations.of(instance).acknowledge(
      { id: "AwsSolutions-EC28", reason: "No detailed monitoring: the machine lives hours." },
      {
        id: "AwsSolutions-EC29",
        reason: "No termination protection: the machine must be able to remove itself.",
      },
    );

    const document = new CfnDocument(this, "CheckServer", {
      documentType: "Command",
      content: checkDocument(bucket.bucketName, this.region),
    });
    new CfnOutput(this, "InstanceId", { value: instance.instanceId });
    new CfnOutput(this, "CheckDocument", { value: document.ref });
    operatorRole(this, document, [instance]);
  }
}

/** Runs check_server.py on the machine; `aws` comes from the server's image. */
function checkDocument(bucketName: string, region: string) {
  return {
    schemaVersion: "2.2",
    description: "Check the deployed vindex-server (ADR 0017)",
    parameters: { phase: { type: "String", allowedValues: ["write", "after-reboot"] } },
    mainSteps: [
      {
        action: "aws:runShellScript",
        name: "checkServer",
        inputs: {
          timeoutSeconds: "1800",
          runCommand: [
            "set -eu",
            // 2: done, with warnings.
            "cloud-init status --wait >/dev/null || [ $? -eq 2 ] || { tail -n 50 /var/log/cloud-init-output.log; exit 1; }",
            "mkdir -p /opt/check && cd /opt/check",
            "cat > check_server.py <<'CHECK_SERVER_EOF'",
            read("check_server.py"),
            "CHECK_SERVER_EOF",
            "if [ ! -d siftsmall ]; then",
            `  docker run --rm --network host --user 0 -e AWS_REGION=${region} -v /opt/check:/out --entrypoint aws "$(cat /etc/vindex/image)" s3 cp --only-show-errors s3://${bucketName}/datasets/siftsmall.tar.gz /out/`,
            "  tar -xzf siftsmall.tar.gz",
            "fi",
            "python3 check_server.py '{{ phase }}' siftsmall",
          ],
        },
      },
    ],
  };
}
