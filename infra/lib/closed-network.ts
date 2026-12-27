import { Validations } from "aws-cdk-lib";
import * as ec2 from "aws-cdk-lib/aws-ec2";
import type { Construct } from "constructs";

/** One public subnet without inbound traffic, for machines reached through SSM (CONVENTIONS). */
export function closedNetwork(scope: Construct, az: string, who: string) {
  const vpc = new ec2.Vpc(scope, "Vpc", {
    availabilityZones: [az],
    natGateways: 0,
    subnetConfiguration: [{ name: "public", subnetType: ec2.SubnetType.PUBLIC }],
    gatewayEndpoints: { S3: { service: ec2.GatewayVpcEndpointAwsService.S3 } },
  });
  Validations.of(vpc).acknowledge({
    id: "AwsSolutions-VPC7",
    reason: "No flow logs: the network exists for hours and accepts no inbound traffic.",
  });

  const securityGroup = new ec2.SecurityGroup(scope, "SecurityGroup", {
    vpc,
    description: `${who}: no inbound, outbound HTTPS and HTTP`,
    allowAllOutbound: false,
  });
  securityGroup.addEgressRule(ec2.Peer.anyIpv4(), ec2.Port.tcp(443), "HTTPS");
  // Ubuntu's default package mirrors; apt checks signatures.
  securityGroup.addEgressRule(ec2.Peer.anyIpv4(), ec2.Port.tcp(80), "HTTP");
  return { vpc, securityGroup };
}
