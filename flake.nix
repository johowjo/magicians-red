{
  description = "Development environment for adaptive GPU points-to analysis";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs = { self, nixpkgs }:
    let
      supportedSystems = [ "aarch64-darwin" "x86_64-darwin" "x86_64-linux" "aarch64-linux" ];
      forAllSystems = nixpkgs.lib.genAttrs supportedSystems;
    in {
      devShells = forAllSystems (system:
        let
          pkgs = import nixpkgs { inherit system; };
          baseShell = pkgs.mkShell {
            packages = (with pkgs; [
              bear
              clang
              clang-tools
              cmake
              ncurses
              ninja
              python3
            ]) ++ pkgs.lib.optionals (system == "x86_64-linux") (with pkgs.rocmPackages; [
              clr
              rocminfo
            ]) ++ pkgs.lib.optionals (system == "x86_64-linux") (with pkgs; [
              llvmPackages_21.llvm
              z3
            ]);

            shellHook = ''
              echo "Adaptive GPU PTA development shell"
              echo "Build: cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build"
            '';
          };
        in {
          default = baseShell;
          paper = pkgs.mkShell {
            packages = [
              pkgs.gnumake
              pkgs.poppler-utils
              (pkgs.texlive.combine {
                inherit (pkgs.texlive) scheme-medium ncctools comment preprint libertine inconsolata newtx pgfplots upquote totpages environ hyperxmp ifmtarg doclicense;
              })
            ];
            shellHook = ''
              echo "Paper shell: latexmk and pdfLaTeX are available"
            '';
          };
        });
    };
}
