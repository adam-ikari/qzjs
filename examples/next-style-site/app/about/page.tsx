import { h, Fragment, type Html } from "../../lib/mini-next";

export const title = "About";

export default function About(): Html {
    const file = path.join("/srv", "app", "app", "about", "page.tsx");
    return (
        <Fragment>
            <h1>About</h1>
            <p>path: {file}</p>
            <p>basename: {path.basename(file)} ext: {path.extname(file)}</p>
            <p><a href="/">home</a></p>
        </Fragment>
    );
}
