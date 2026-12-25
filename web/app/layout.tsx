import type { Metadata } from "next";
import "./globals.css";

export const metadata: Metadata = {
  title: "Besh — Native C shell · 原生 Shell",
  description: "Explore Besh, an independent C shell with Bash-style scripts, directory stacks and inline suggestions. 在浏览器中体验 Besh。",
  icons: { icon: "/besh/mark.svg" },
  openGraph: { title: "Besh — Native C shell", description: "Interactive manual and WebAssembly lexer", url: "https://hotsteel2901.github.io/besh/" }
};

export default function Layout({ children }: { children: React.ReactNode }) {
  return <html lang="en"><body>{children}</body></html>;
}
