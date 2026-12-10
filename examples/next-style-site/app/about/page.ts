import { layout } from "../../lib/mini-next";
export function load() {
    const file = path.join("/srv", "app", "app", "about", "page.ts");
    return { file: file, base: path.basename(file), ext: path.extname(file) };
}
export default function About(props: any): string {
    return layout("About", "<h1>About</h1><p>path: " + props.file + "</p>" +
        "<p>basename: " + props.base + " ext: " + props.ext + "</p><p><a href=\"/\">home</a></p>");
}
