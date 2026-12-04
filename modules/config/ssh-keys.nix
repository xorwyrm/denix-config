{delib, ...}:
delib.module {
  name = "sshKeys";

  options.sshKeys = with delib; {
    personal = readOnly (listOfOption str [
      "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIB7fPGt6KAzwOVQqOV0JT74unUXDbdQHvD3yufYyvLKW mars@navis-win"
      "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIBsHqYKt58eFcZo7UdPX45CaEhLeGge+cE1Gdt74IHSv MacBook"
      "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIL2vmQG3o3yMTXUbHYM7evCpUo/V+gK8Lofajt/hEjrB navis"
      "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIARRfEXoLrza1riqJJb0qFVYqOhNpXJEP9VI11K2RPJH marshall@navis"
      "ecdsa-sha2-nistp256 AAAAE2VjZHNhLXNoYTItbmlzdHAyNTYAAAAIbmlzdHAyNTYAAABBBKRBwdnopyERxlOH650eeDYbuH2Kp8vxHgaCMzYNEchpnGHDdEXFCJUNuYqznh9PbBsDEk7jc9ppJb/fd41vWSA= navis-tpm-polaris"
    ]);

    agents = readOnly (attrsOfOption str {
      argo = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAINmHB1IqZ2XbtRnxyXL7uAnuFB1e8dhGhBlHTTFL0IKU fleet-builder";
      polaris = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIGEtGBP9oDI1KcX1ZPh/QL/7TJzykmRN4zB3KljtG8BP fleet-polaris";
      canis = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAICCjjPRNWczwWtChAMOGLYHKTRvmhw1pNvy29b36hifi fleet-canis";
      vela = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIDbGJc5nBO/luH62TKk8L1KJQ/G1XIWcYVBohiRg6gru fleet-vela";
      navis = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAILXHezNopXrrVepuwOW9DUV5brv1bDmXftCwCgQl8DZ/ fleet-navis";
    });

    t3Deploy = readOnly (strOption "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIKDUtTH6Q1dhBf6GgMZDPnFBzpeNcx+emd7BRRFYPGGF t3-channel-deploy@argo");
  };
}
