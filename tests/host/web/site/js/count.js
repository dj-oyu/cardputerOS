window.addEventListener("load", () => console.log("load", document.readyState, document.querySelectorAll("button").length));
document.addEventListener("DOMContentLoaded", () => console.log("ready", document.title));
Promise.resolve().then(() => console.log("job runs"));
