import { redirect } from "next/navigation";

// A server-side redirect: Next throws its redirect error, the runtime turns it
// into a 307 with a Location header, and the client follows to /about.
export default function RedirectPage(): never {
    redirect("/about");
}
