import { layout, h, Fragment } from "../../lib/mini-next";

export function load() {
    const file = path.join("/srv", "app", "app", "about", "page.tsx");
    return { file: file, base: path.basename(file), ext: path.extname(file) };
}

export default function About(props: any) {
    return layout("About",
        <div>
            <h1>About</h1>
            <p>path: {props.file}</p>
            <p>basename: {props.base} ext: {props.ext}</p>
            <p><a href="/">home</a></p>
        </div>);
}
