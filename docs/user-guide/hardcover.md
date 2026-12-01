# Hardcover sync

KatiePoint pushes your reading progress to [Hardcover](https://hardcover.app): the book you are reading, how far through it you are, the days you read it on, and "Read" when you finish. It only needs one thing from you, an API key, pasted once through the web UI.

## 1. Create an API key on Hardcover

1. Sign in to Hardcover and open this link, which opens the new-key form with the right permissions already ticked (the device shows it as a QR code too):

   **https://hardcover.app/account/api/keys/new?scope=read:me+read:catalog+read:library+write:library**

   Or go to **https://hardcover.app/account/api**, press **Create an API key**, and tick these four permissions yourself:
   - `read:me` (who you are)
   - `read:catalog` (find your books by ISBN)
   - `read:library` (what is already on your shelves)
   - `write:library` (add books, update progress, mark as Read)

   That is everything KatiePoint uses. **All** also works but gives the key full access to your account, including deleting it, so prefer the four.
2. Give it any name you like (for example `KatiePoint`) and an expiry you are happy with. After it expires, pushes stop until you paste a new key.
3. Press create. A box appears titled **Your new API key**. The key is a long string that starts with `hc_pat_` followed by random letters and numbers. Copy the whole string.

Keep it to yourself: anyone with the key can write to your Hardcover library. If it ever leaks, delete it on that same page and create a new one.

## 2. Paste the key into the device

1. On the device, open **File Transfer** from the Home screen and start the web UI (the device joins your Wi-Fi, or creates a hotspot, and shows an address).
2. Open that address in a browser on your phone or computer.
3. Go to **Settings → Hardcover**.
4. Paste the key into **Hardcover API Token** and press **Save**.

The field then shows *(saved - paste a new token to replace it)*. The key is stored on the SD card and is never shown again; to change it, paste a new one over it.

## 3. What happens next

Nothing else to set up. KatiePoint pushes from your reading stats, so a book needs a reading session on the device before it can be pushed, and the book must exist on Hardcover: it is matched by the ISBN inside the EPUB.

- **X4 Pro, X4C and Picco:** every time you close a book or the device sleeps from the reader, the session is pushed in the background. You will not see anything happen.
- **X3 and X4:** the push runs when the device goes to sleep from the reader, for up to three books that are out of date. These boards do not have the memory to sync while a book is open.
- **Every board:** the **Stats** screen has a **Push to Hardcover** button at the top of the Overview tab, with a row that reads Auto, Manual or Not set up. Use it after a reading session on a board without automatic sync, or any time you want to force a push.

Hardcover marks a book **Read** when KatiePoint records it as finished, at 95% of the way through. A book that Hardcover already has at the same position, or already has as Read, is skipped.

## Rating a book you finished

When you page past the end of a book, KatiePoint asks you to rate it: 5 stars down to 1, or **Not now**. The rating goes to Hardcover with the next push, so it is fine to answer with no Wi-Fi; it waits on the card until the device is next online. Not now means it will not ask again for that book. To rate later, or change a rating, open the book's context menu → Hardcover → **Rate** (the Hardcover entry in that menu needs Dev Mode on, under Settings → System).

## Reading offline

You do not need a connection while reading. The device keeps every day's reading in its own stats, and the next push replays each day Hardcover has not seen yet as a dated progress update, oldest first (up to 15 days per push, the rest on the push after). Hardcover then shows the pages for each day where they belong.

## Things worth knowing

- **Pages read on Hardcover's stats tiles only count finished books.** KatiePoint's pushes do create dated journal entries ("Updated progress from 61% to 80%"), but Hardcover's monthly stats and challenge totals add the pages only once the book is Read. That is Hardcover's behaviour, not a sync problem.
- **Progress is sent as a percentage.** Hardcover shows it as pages when the matched edition has a page count, and as a percentage otherwise.
- **Starting over:** if you delete a book's data on hardcover.app, open Push to Hardcover; when it says Hardcover is already up to date, choose **Push again** to resend everything.
- **"Book not found on Hardcover"** means no edition matched the EPUB's ISBN. Add the book to your Hardcover library by hand and push again.
