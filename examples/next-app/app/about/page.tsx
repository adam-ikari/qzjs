import path from "node:path";

// The values are real at runtime: in the standalone output cwd is the app directory.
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
