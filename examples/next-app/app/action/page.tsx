import { redirect } from "next/navigation";

// A server action bound to a form: the no-JS submission posts multipart data
// plus the action id back to this route, the action runs on the server, and
// the redirect becomes the response.
export default function ActionPage() {
    async function submit(formData: FormData) {
        "use server";
        const n = Number(formData.get("n") || 0);
        redirect("/about?n=" + (n + 1));
    }
    return (
        <main>
            <h1>action</h1>
            <form action={submit}>
                <input name="n" defaultValue="1" />
                <button type="submit">go</button>
            </form>
        </main>
    );
}
