#!/usr/bin/env python3
"""Генератор спам- и обычных писем для обучения спам-фильтра.

Создаёт CSV в формате датасета UCI SMS Spam Collection (как spam.csv):
    Category,Message
    spam,"..."
    ham,"..."

Файл загружается напрямую спам-фильтром:
    ./build/spam_filter spam_generated.csv

Примеры:
    python3 generate_emails.py --count 2000 -o spam_generated.csv
    python3 generate_emails.py --count 1000 --spam-rate 0.4
"""

import argparse
import csv
import random

# Шаблоны спам-писем
SPAM_TEMPLATES = [
    "Congratulations! You have won {prize}! Claim now at {url} or call {phone}",
    "URGENT! Your mobile number has won {amount} in our lottery. Call {phone} now!",
    "Free entry to win {prize}. Text WIN to {short_code}. T&Cs apply",
    "Cheap {product} - 80% OFF! No prescription needed. Order now at {url}",
    "You have been selected for a free {prize}. Click {url} within 24 hours!",
    "Earn {amount} per week working from home. No experience needed. Reply NOW!",
    "Your account has been suspended. Verify your details at {url} immediately",
    "Lose 10kg in 30 days guaranteed! Special discount today only: {url}",
    "Get a gift card worth {amount}. Limited offer, claim here: {url}",
    "You have 1 unread message from a secret admirer. View it free: {url}",
    "WINNER! Your code {code} matched in our weekly draw. Call {phone} to claim {prize}",
    "Exclusive offer! {product} at unbeatable prices. Sale ends midnight: {url}",
    "Your loan of {amount} has been approved! No credit check. Apply at {url}",
    "Last chance to win {prize}! Offer expires tonight. Text CLAIM to {short_code}",
    "FREE ringtones, wallpapers and games for your phone. Download now: {url}",
    "Attention! Unusual activity detected. Confirm your identity at {url} or lose access",
    "Make {amount} fast! Simple 5 minute job, paid daily. Reply YES to start",
    "Congratulations, you are our 1000000th visitor! Collect your {prize}: {url}",
    "Cheap flights to {place} from {amount}. Book now, only 3 seats left!",
    "Get rid of debt in 30 days. Free consultation, call {phone} today!",
]

# Шаблоны обычных писем (ham)
HAM_TEMPLATES = [
    "Hey, are we still on for lunch tomorrow at {place}?",
    "Do not forget about the {meeting} meeting at {time}.",
    "Thanks for your help with the {project} project, really appreciate it.",
    "I will be {minutes} minutes late, sorry! Traffic is terrible.",
    "Can you send me the {doc} file when you get a chance?",
    "Happy birthday! Have a great day, see you at the party.",
    "The {event} was great, we should go again sometime.",
    "Just got home. The movie was {adjective}, you would love it.",
    "Mom said dinner is at {time}, do not be late.",
    "Did you finish the {subject} assignment? I need help with question {number}.",
    "Good luck with your exam tomorrow! Let me know how it goes.",
    "I left your charger at the office, I will bring it on Monday.",
    "The weather is amazing today, want to go for a walk after work?",
    "Reminder: gym session at {time} tomorrow. Do not bail on me again.",
    "Just booked tickets for the {event} on Saturday, you are welcome to join.",
    "Can we move our call to {time}? Something came up at work.",
    "Your parcel has arrived, I signed for it and left it at reception.",
    "Thanks for the recipe! Made it last night and everyone loved it.",
    "I am on vacation next week, let us catch up when I am back.",
    "The kids are staying over at grandmas, so we are free on Friday.",
]

FILLERS = {
    "prize": ["$1000 cash", "an iPhone", "a luxury cruise", "free cinema tickets",
              "a $500 gift card", "a new laptop", "a weekend getaway", "free concert tickets"],
    "amount": ["$500", "$1000", "$2500", "$5000", "$10000", "£500", "£1000"],
    "url": ["http://win-prize.example.com", "http://best-deals.example.com",
            "http://claim-now.example.com", "http://free-stuff.example.com",
            "http://hot-offers.example.com", "http://quick-cash.example.com"],
    "phone": ["08712345678", "09098765432", "44800123456", "08001112233"],
    "short_code": ["87121", "80880", "61000", "89012"],
    "product": ["viagra", "weight loss pills", "designer watches", "replica bags",
                "smartphones", "herbal supplements"],
    "code": ["A7X42", "ZK913", "QQ771", "LM520"],
    "place": ["the Italian place", "that sushi bar", "the food court", "Joes cafe"],
    "meeting": ["team", "weekly sync", "budget", "planning", "one-on-one"],
    "project": ["website", "report", "presentation", "migration", "redesign"],
    "minutes": ["5", "10", "15", "20", "30"],
    "doc": ["invoice", "contract", "report", "presentation", "spreadsheet"],
    "event": ["concert", "movie", "football match", "exhibition", "quiz night"],
    "adjective": ["fantastic", "hilarious", "brilliant", "a bit slow but good", "surprisingly good"],
    "subject": ["math", "history", "physics", "chemistry", "economics"],
    "number": ["1", "2", "3", "4", "5"],
    "time": ["10:00", "11:30", "12:00", "14:00", "17:30", "18:00", "19:00", "20:30"],
}


def fill_template(template, rng):
    """Подставляет случайные значения в шаблон."""
    result = template
    for key, values in FILLERS.items():
        if "{" + key + "}" in result:
            result = result.replace("{" + key + "}", rng.choice(values))
    return result


def main():
    parser = argparse.ArgumentParser(
        description="Генерация спам- и обычных писем для спам-фильтра")
    parser.add_argument("--count", type=int, default=2000,
                        help="Общее количество писем (по умолчанию 2000)")
    parser.add_argument("--spam-rate", type=float, default=0.15,
                        help="Доля спама (по умолчанию 0.15)")
    parser.add_argument("-o", "--output", default="spam_generated.csv",
                        help="Имя выходного CSV-файла")
    parser.add_argument("--seed", type=int, default=None,
                        help="Seed генератора случайных чисел для воспроизводимости")
    args = parser.parse_args()

    if not 0.0 <= args.spam_rate <= 1.0:
        parser.error("--spam-rate должен быть в диапазоне [0.0, 1.0]")
    if args.count < 2:
        parser.error("--count должен быть >= 2")

    rng = random.Random(args.seed)

    spam_count = 0
    with open(args.output, "w", newline="", encoding="utf-8") as f:
        writer = csv.writer(f)
        writer.writerow(["Category", "Message"])
        for _ in range(args.count):
            is_spam = rng.random() < args.spam_rate
            templates = SPAM_TEMPLATES if is_spam else HAM_TEMPLATES
            message = fill_template(rng.choice(templates), rng)
            writer.writerow(["spam" if is_spam else "ham", message])
            spam_count += is_spam

    print(f"Сгенерировано {args.count} писем "
          f"({spam_count} спам, {args.count - spam_count} обычных)")
    print(f"Файл: {args.output}")
    print(f"Обучение фильтра: ./build/spam_filter {args.output}")


if __name__ == "__main__":
    main()
