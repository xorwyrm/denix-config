{
  inputs,
  pkgs,
  nugetDepsFile ? ./jellyfin-nuget-deps.json,
}: let
  serverVersion = builtins.head (builtins.match ''.*AssemblyVersion\("([^"]+)"\).*'' (builtins.readFile (inputs.jellyfin-src + "/SharedVersion.cs")));

  fetchNupkg = pkgs.callPackage (inputs.nixpkgs + "/pkgs/build-support/dotnet/fetch-nupkg") {
    inherit (pkgs.dotnetCorePackages) patchNupkgs nugetPackageHook;
  };

  jellyfin-web = pkgs.jellyfin-web.overrideAttrs (old: {
    version = (builtins.fromJSON (builtins.readFile (inputs.jellyfin-web-src + "/package.json"))).version;
    src = {
      outPath = inputs.jellyfin-web-src;
      inherit (inputs._meta.jellyfin-web-src) rev;
    };
    npmDeps = let
      packageLock = builtins.fromJSON (builtins.readFile (inputs.jellyfin-web-src + "/package-lock.json"));
      pdfjsPath = "node_modules/pdfjs-dist";
      pdfjs = packageLock.packages.${pdfjsPath} or null;
    in
      pkgs.importNpmLock {
        npmRoot = inputs.jellyfin-web-src;
        packageLock =
          packageLock
          // {
            packages =
              removeAttrs packageLock.packages ["node_modules/pdfjs-dist/node_modules/canvas"]
              // pkgs.lib.optionalAttrs (pdfjs != null) {
                ${pdfjsPath} =
                  pdfjs
                  // {
                    optionalDependencies = removeAttrs (pdfjs.optionalDependencies or {}) ["canvas"];
                  };
              };
          };
      };
    nativeBuildInputs =
      builtins.filter
      (input: (input.pname or "") != "npm-config-hook")
      (old.nativeBuildInputs or [])
      ++ [pkgs.importNpmLock.npmConfigHook];
  });
in
  (pkgs.jellyfin.override {
    inherit jellyfin-web;
    dotnetCorePackages =
      pkgs.dotnetCorePackages
      // {
        sdk_9_0 = pkgs.dotnetCorePackages.sdk_10_0;
        aspnetcore_9_0 = pkgs.dotnetCorePackages.aspnetcore_10_0;
      };
  }).overrideAttrs (old: {
    version = serverVersion;
    src = inputs.jellyfin-src;
    nugetDeps = nugetDepsFile;
    buildInputs =
      (old.buildInputs or [])
      ++ (map fetchNupkg (pkgs.lib.importJSON nugetDepsFile));
  })
