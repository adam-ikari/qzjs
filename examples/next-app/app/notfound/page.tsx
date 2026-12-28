import { notFound } from "next/navigation";

// notFound() from a page is a different path than an unmatched URL: the page
// runs, throws Next's not-found error, and the runtime answers 404.
export default function Missing(): never {
    notFound();
}
