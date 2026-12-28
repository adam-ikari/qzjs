/** @type {import('next').NextConfig} */
const nextConfig = {
    typescript: { ignoreBuildErrors: true },
    eslint: { ignoreDuringBuilds: true },
    // qzjs target: a pure-JS standalone server that does not depend on native modules at runtime.
    output: "standalone",
    // sharp is a native module; turn off image optimization so no .node is loaded at runtime.
    images: { unoptimized: true },
};

export default nextConfig;
