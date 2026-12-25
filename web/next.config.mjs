/** @type {import('next').NextConfig} */
const nextConfig = {
  output: "export",
  trailingSlash: true,
  experimental: { cpus: 2 },
  basePath: "/besh",
  images: { unoptimized: true },
};

export default nextConfig;
