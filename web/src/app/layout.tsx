import type { Metadata } from "next";
import { Space_Grotesk, Plus_Jakarta_Sans } from "next/font/google";
import "./globals.css";
import { GameProvider } from "@/lib/game-context";

const spaceGrotesk = Space_Grotesk({
  variable: "--font-display",
  subsets: ["latin"],
  weight: ["500", "600", "700"],
});

const plusJakarta = Plus_Jakarta_Sans({
  variable: "--font-sans",
  subsets: ["latin"],
  weight: ["400", "500", "600", "700"],
});

export const metadata: Metadata = {
  title: "Poker Agent — Heads-Up No-Limit Hold'em",
  description:
    "Play 1v1 Heads-Up No-Limit Hold'em against the trained poker bot and inspect its internal decision model.",
};

export default function RootLayout({ children }: LayoutProps<"/">) {
  return (
    <html
      lang="en"
      className={`${spaceGrotesk.variable} ${plusJakarta.variable} h-full antialiased`}
    >
      <body className="min-h-screen flex flex-col bg-[#07080A] text-[#F2F4F7] font-sans overflow-x-hidden selection:bg-[#F5C400]/30 selection:text-[#F2F4F7]">
        <GameProvider>
          <main className="flex-1 flex flex-col">{children}</main>
        </GameProvider>
      </body>
    </html>
  );
}
