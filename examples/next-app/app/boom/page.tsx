// A page that throws: Next renders its error page with status 500. Used by
// the smoke to check that error rendering works on qzjs. Dynamic so the build
// does not fail while prerendering it.
export const dynamic = "force-dynamic";

export default function Boom(): never {
    throw new Error("boom");
}
