import path from "node:path";

// 值都是运行期真实的：standalone 里 cwd 指向应用目录。
export default function About() {
  const cwd = process.cwd();
  const file = path.join(cwd, "app", "about", "page.tsx");
  return (
    <main>
      <h1>About</h1>
      <p>{"cwd: " + cwd}</p>
      <p>{"page: " + path.basename(file) + " (" + path.extname(file) + ")"}</p>
      <a href="/">home</a>
    </main>
  );
}
