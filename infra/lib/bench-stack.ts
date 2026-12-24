import { readFileSync } from "node:fs";
import { CfnOutput, Fn, Stack, Validations, type StackProps } from "aws-cdk-lib";
import * as ec2 from "aws-cdk-lib/aws-ec2";
import { ManagedPolicy, PolicyStatement, Role, ServicePrincipal } from "aws-cdk-lib/aws-iam";
import type { IBucket } from "aws-cdk-lib/aws-s3";
import { CfnDocument } from "aws-cdk-lib/aws-ssm";
import type { Construct } from "constructs";

export const MACHINES = [
  { id: "X86", instanceType: "c7i.2xlarge", amiArch: "amd64" },
  { id: "Arm", instanceType: "c7g.2xlarge", amiArch: "arm64" },
];

const SCRIPT = readFileSync(new URL("../scripts/run-bench.sh", import.meta.url), "utf8");

export interface BenchStackProps extends StackProps {
  bucket: IBucket;
  /** Availability zone for both machines. */
  az: string;
  /** Hours after boot at which a machine terminates, whatever it is doing. */
  maxHours: number;
}

/** The machines of one benchmark run; created and destroyed by bench/cloud.py (ADR 0014). */
export class BenchStack extends Stack {
  constructor(scope: Construct, id: string, props: BenchStackProps) {
    super(scope, id, props);
    const { bucket, az, maxHours } = props;
    // SSM allows a command at most 48 h, and its timeout is one hour above the cap.
    if (!Number.isInteger(maxHours) || maxHours < 1 || maxHours > 47) {
      throw new Error(`maxHours must be a whole number from 1 to 47, got ${maxHours}`);
    }

    const vpc = new ec2.Vpc(this, "Vpc", {
      availabilityZones: [az],
      natGateways: 0,
      subnetConfiguration: [{ name: "public", subnetType: ec2.SubnetType.PUBLIC }],
      gatewayEndpoints: { S3: { service: ec2.GatewayVpcEndpointAwsService.S3 } },
    });
    Validations.of(vpc).acknowledge({
      id: "AwsSolutions-VPC7",
      reason: "No flow logs: the network exists for hours and accepts no inbound traffic.",
    });

    const securityGroup = new ec2.SecurityGroup(this, "SecurityGroup", {
      vpc,
      description: "Benchmark machines: no inbound, outbound HTTPS and HTTP",
      allowAllOutbound: false,
    });
    securityGroup.addEgressRule(ec2.Peer.anyIpv4(), ec2.Port.tcp(443), "HTTPS");
    // Ubuntu's default package mirrors; apt checks signatures.
    securityGroup.addEgressRule(ec2.Peer.anyIpv4(), ec2.Port.tcp(80), "HTTP");

    const role = new Role(this, "Role", {
      assumedBy: new ServicePrincipal("ec2.amazonaws.com"),
      managedPolicies: [ManagedPolicy.fromAwsManagedPolicyName("AmazonSSMManagedInstanceCore")],
    });
    role.addToPolicy(
      new PolicyStatement({
        actions: ["s3:GetObject"],
        resources: [bucket.arnForObjects("datasets/*")],
      }),
    );
    role.addToPolicy(
      new PolicyStatement({
        actions: ["s3:PutObject"],
        resources: [bucket.arnForObjects("results/*")],
      }),
    );
    Validations.of(role).acknowledge(
      {
        id: "AwsSolutions-IAM4",
        reason: "AmazonSSMManagedInstanceCore is AWS's policy for SSM-only access.",
      },
      {
        id: "AwsSolutions-IAM5",
        reason: "Object wildcards under datasets/ and results/ only: names are not known ahead.",
      },
    );

    for (const { id, instanceType, amiArch } of MACHINES) {
      const userData = ec2.UserData.forLinux();
      // First, so the machine ends even if nothing else ever runs on it.
      userData.addCommands(`shutdown -P +${maxHours * 60}`, ...capSurvivesReboot(maxHours));
      const instance = new ec2.Instance(this, id, {
        vpc,
        vpcSubnets: { subnetType: ec2.SubnetType.PUBLIC },
        instanceType: new ec2.InstanceType(instanceType),
        machineImage: ec2.MachineImage.fromSsmParameter(
          `/aws/service/canonical/ubuntu/server/24.04/stable/current/${amiArch}/hvm/ebs-gp3/ami-id`,
          { os: ec2.OperatingSystemType.LINUX },
        ),
        securityGroup,
        role,
        userData,
        associatePublicIpAddress: true,
        httpTokens: ec2.HttpTokens.REQUIRED,
        instanceInitiatedShutdownBehavior: ec2.InstanceInitiatedShutdownBehavior.TERMINATE,
        propagateTagsToVolumeOnCreation: true,
        blockDevices: [
          {
            deviceName: "/dev/sda1",
            volume: ec2.BlockDeviceVolume.ebs(40, {
              encrypted: true,
              volumeType: ec2.EbsDeviceVolumeType.GP3,
            }),
          },
        ],
      });
      Validations.of(instance).acknowledge(
        { id: "AwsSolutions-EC28", reason: "No detailed monitoring: the machine lives hours." },
        {
          id: "AwsSolutions-EC29",
          reason: "No termination protection: the machine must be able to remove itself.",
        },
      );
      new CfnOutput(this, `${id}InstanceId`, { value: instance.instanceId });
    }

    const document = new CfnDocument(this, "RunBench", {
      documentType: "Command",
      content: runBenchDocument(bucket.bucketName, maxHours),
    });
    new CfnOutput(this, "DocumentName", { value: document.ref });
  }
}

/** `shutdown` is forgotten on reboot, and user data runs once: re-arm it on every boot. */
function capSurvivesReboot(maxHours: number): string[] {
  const script = "/var/lib/cloud/scripts/per-boot/bench-deadline.sh";
  return [
    `echo $(( $(date +%s) + ${maxHours * 3600} )) > /var/lib/bench-deadline`,
    `cat > ${script} <<'EOF'
#!/bin/sh
left=$(( ($(cat /var/lib/bench-deadline) - $(date +%s)) / 60 ))
if [ "$left" -lt 0 ]; then left=0; fi
shutdown -P "+$left"
EOF`,
    `chmod +x ${script}`,
  ];
}

function runBenchDocument(bucketName: string, maxHours: number) {
  const string = (rule: { allowedPattern?: string; allowedValues?: string[] }) => ({
    type: "String",
    ...rule,
  });
  return {
    schemaVersion: "2.2",
    description: "Run one benchmark session and upload its results (ADR 0014)",
    parameters: {
      commit: string({ allowedPattern: "^[0-9a-f]{40}$" }),
      dataset: string({ allowedValues: ["siftsmall", "sift1m"] }),
      grid: string({ allowedPattern: "^[a-z0-9-]+$" }),
      runId: string({ allowedPattern: "^[a-zA-Z0-9-]+$" }),
      label: string({ allowedValues: MACHINES.map((m) => m.instanceType) }),
    },
    mainSteps: [
      {
        action: "aws:runShellScript",
        name: "runBench",
        inputs: {
          timeoutSeconds: String((maxHours + 1) * 3600),
          // SSM runs this with sh, so the script is written out and started with bash. The
          // patterns above keep quotes out of every value.
          runCommand: [
            "cat > /root/run-bench.sh <<'RUN_BENCH_EOF'",
            SCRIPT,
            "RUN_BENCH_EOF",
            Fn.join("", [
              "COMMIT='{{ commit }}' DATASET='{{ dataset }}' GRID='{{ grid }}' ",
              `MAX_HOURS=${maxHours} RUN_ID='{{ runId }}' LABEL='{{ label }}' BUCKET='`,
              bucketName,
              "' bash /root/run-bench.sh",
            ]),
          ],
        },
      },
    ],
  };
}
