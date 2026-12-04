{
  config,
  delib,
  ...
}:
delib.module {
  name = "argo";

  nixos.ifEnabled = {
    sops.secrets.pds_env.sopsFile = ../../../../secrets/argo-xorwyrm.yaml;

    services.bluesky-pds = {
      enable = true;
      pdsadmin.enable = true;
      environmentFiles = [config.sops.secrets.pds_env.path];

      settings = {
        PDS_HOSTNAME = "pds.xorwyrm.sh";
        PDS_PORT = 2583;
        PDS_EMAIL_FROM_ADDRESS = "noreply@xorwyrm.sh";
        PDS_CONTACT_EMAIL_ADDRESS = "hi@xorwyrm.sh";
        PDS_BLOB_UPLOAD_LIMIT = "95000000";
      };
    };
  };
}
