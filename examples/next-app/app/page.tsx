const devices = [{ id: 1, name: "thermo", value: 21 }];
export default function Home() {
  return (
    <main>
      <h1>Next-style site on qzjs</h1>
      <p>devices: {devices.length}</p>
      <ul>{devices.map((d) => <li key={d.id}>#{d.id} {d.name} = {d.value}</li>)}</ul>
      <a href="/about">/about</a>
    </main>
  );
}
