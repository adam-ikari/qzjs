/** @type {import('next').NextConfig} */
const nextConfig = {
    typescript: { ignoreBuildErrors: true },
    eslint: { ignoreDuringBuilds: true },
    // qzjs 目标：纯 JS 的 standalone 服务端，运行期不依赖原生模块。
    output: "standalone",
    // sharp 是原生模块；关掉图片优化以免运行期加载 .node。
    images: { unoptimized: true },
};

export default nextConfig;
